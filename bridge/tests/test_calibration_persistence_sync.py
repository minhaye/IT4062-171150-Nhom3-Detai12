"""Isolated persistence and Git/SSH synchronization tests for motor calibration."""

import asyncio
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import calibration_sync as cs  # noqa: E402
import motor_calibration as mc  # noqa: E402


def _git(cwd, *args):
    env = dict(os.environ)
    env["GIT_TERMINAL_PROMPT"] = "0"
    res = subprocess.run(
        ["git", "-C", str(cwd), *args],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise AssertionError(f"git {' '.join(args)} failed in {cwd}:\n{res.stderr}\n{res.stdout}")
    return res.stdout.strip()


class PersistenceTests(unittest.TestCase):
    def test_atomic_save_reload_rapid_updates_and_write_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "motor_calibration.h"
            p = mc.MotorCalibrationProfile()
            for step in range(1, 12):
                p = p.with_gains((100 - step, 100, 99, 98), revision=step + 1)
                mc.save_calibration_atomic(path, p)
            loaded = mc.load_calibration(path)
            self.assertEqual(loaded.gains, (89, 100, 99, 98))
            self.assertEqual(loaded.revision, 12)
            self.assertEqual(loaded.signs, (1, 1, 1, 1))

            # Write failure must preserve previous file intact.
            with patch("motor_calibration.os.replace", side_effect=OSError("disk full")):
                with self.assertRaises(mc.CalibrationError):
                    mc.save_calibration_atomic(path, p.with_gains((50, 50, 50, 50), revision=13))
            self.assertEqual(mc.load_calibration(path).gains, (89, 100, 99, 98))
            self.assertEqual([f.name for f in Path(tmp).iterdir()], ["motor_calibration.h"])

    def test_missing_and_invalid_configs_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "missing.h"
            with self.assertRaises(mc.CalibrationError):
                mc.load_calibration(missing)

            bad = Path(tmp) / "bad.h"
            bad.write_text("#define IT4062_M1_GAIN_PERCENT 49\n", encoding="utf-8")
            with self.assertRaises(mc.CalibrationError):
                mc.load_calibration(bad)


class SyncTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.remote = root / "remote.git"
        self.win = root / "win"
        self.vm = root / "vm"
        self.other = root / "other"

        subprocess.run(["git", "init", "--bare", str(self.remote)], check=True, capture_output=True)
        subprocess.run(["git", "clone", str(self.remote), str(self.win)], check=True, capture_output=True)
        for repo in (self.win,):
            _git(repo, "config", "user.name", "Test")
            _git(repo, "config", "user.email", "test@example.com")
            _git(repo, "checkout", "-b", "main")
            cal = repo / mc.CANONICAL_REL_PATH
            mc.save_calibration_atomic(cal, mc.MotorCalibrationProfile())
            (repo / "README.md").write_text("base\n", encoding="utf-8")
            _git(repo, "add", ".")
            _git(repo, "commit", "-m", "initial")
            _git(repo, "push", "-u", "origin", "main")

        subprocess.run(["git", "clone", "-b", "main", str(self.remote), str(self.vm)], check=True, capture_output=True)
        _git(self.vm, "config", "user.name", "Test")
        _git(self.vm, "config", "user.email", "test@example.com")

    async def test_scoped_commit_preserves_dirty_unrelated_files_and_syncs_vm(self):
        cal_path = self.win / mc.CANONICAL_REL_PATH
        unrelated = self.win / "README.md"
        unrelated.write_text("dirty owner edit\n", encoding="utf-8")
        untracked = self.win / "notes_untracked.txt"
        untracked.write_text("secret\n", encoding="utf-8")

        mc.save_calibration_atomic(
            cal_path, mc.MotorCalibrationProfile(gains=(97, 96, 95, 94), revision=2)
        )

        # Fake SSH runner executing the remote command locally against self.vm.
        def fake_ssh_run(remote_cmd):
            # Rewrite self.vm path if needed (remote_cmd already points to self.vm).
            return subprocess.run(
                ["bash", "-c", remote_cmd] if os.name != "nt" else ["git", "-C", str(self.vm), "rev-parse", "HEAD"],
                capture_output=True,
                text=True,
                check=False,
            )

        syncer = cs.CalibrationSynchronizer(
            self.win, ssh_host="minh@networklab", remote_repo=str(self.vm), enabled=True
        )
        # On Windows where bash may not be on PATH, use git directly in _run_ssh mock.
        def run_vm_ff(_cmd):
            _git(self.vm, "fetch", "origin", "main")
            _git(self.vm, "merge", "--ff-only", "origin/main")
            head = _git(self.vm, "rev-parse", "HEAD")
            return subprocess.CompletedProcess(["ssh"], 0, stdout=head + "\n", stderr="")

        syncer._run_ssh = run_vm_ff
        syncer.mark_saved()
        res = await syncer.sync()
        self.assertEqual(res["github_sync"], "SYNCED")
        self.assertEqual(res["vm_sync"], "SYNCED")
        self.assertEqual(_git(self.win, "rev-parse", "HEAD"), _git(self.vm, "rev-parse", "HEAD"))

        # Unrelated dirty & untracked files MUST NOT be committed.
        committed_files = _git(self.win, "diff-tree", "--no-commit-id", "--name-only", "-r", "HEAD").splitlines()
        self.assertEqual(committed_files, [mc.CANONICAL_REL_PATH.as_posix()])
        self.assertEqual(unrelated.read_text(encoding="utf-8"), "dirty owner edit\n")
        self.assertTrue(untracked.exists())

    async def test_remote_unavailable_and_retry_recovery(self):
        cal_path = self.win / mc.CANONICAL_REL_PATH
        mc.save_calibration_atomic(
            cal_path, mc.MotorCalibrationProfile(gains=(90, 91, 92, 93), revision=2)
        )
        syncer = cs.CalibrationSynchronizer(self.win, remote_name="missing_remote", enabled=True)
        syncer.mark_saved()
        failed = await syncer.sync()
        self.assertEqual(failed["github_sync"], "FAILED")
        # Local file remains saved.
        self.assertEqual(mc.load_calibration(cal_path).gains, (90, 91, 92, 93))

        # Recovery when network/remote becomes available.
        syncer.remote_name = "origin"
        recovered = await syncer.sync()
        self.assertEqual(recovered["github_sync"], "SYNCED")

    async def test_non_fast_forward_conflict_refuses_force_push_or_reset(self):
        subprocess.run(["git", "clone", "-b", "main", str(self.remote), str(self.other)], check=True, capture_output=True)
        _git(self.other, "config", "user.name", "Other")
        _git(self.other, "config", "user.email", "other@example.com")
        (self.other / "README.md").write_text("remote advance\n", encoding="utf-8")
        _git(self.other, "add", "README.md")
        _git(self.other, "commit", "-m", "remote commit")
        _git(self.other, "push", "origin", "main")

        cal_path = self.win / mc.CANONICAL_REL_PATH
        mc.save_calibration_atomic(
            cal_path, mc.MotorCalibrationProfile(gains=(88, 88, 88, 88), revision=2)
        )
        syncer = cs.CalibrationSynchronizer(self.win, enabled=True)
        syncer.mark_saved()
        res = await syncer.sync()
        self.assertEqual(res["github_sync"], "FAILED")
        self.assertIn("non-fast-forward", res["sync_error"])
        # Local calibration still preserved.
        self.assertEqual(mc.load_calibration(cal_path).gains, (88, 88, 88, 88))

    async def test_push_rejected_branch_protection_and_vm_unavailable(self):
        cal_path = self.win / mc.CANONICAL_REL_PATH
        mc.save_calibration_atomic(
            cal_path, mc.MotorCalibrationProfile(gains=(85, 86, 87, 88), revision=2)
        )
        syncer = cs.CalibrationSynchronizer(
            self.win, ssh_host="minh@networklab", remote_repo=str(self.vm), enabled=True
        )
        orig_run_git = syncer._run_git

        def protected_git(*args):
            if args and args[0] == "push":
                return subprocess.CompletedProcess(
                    ["git"], 1, stdout="", stderr="remote: error: GH006: Protected branch update failed"
                )
            return orig_run_git(*args)

        syncer._run_git = protected_git
        syncer.mark_saved()
        pr_res = await syncer.sync()
        self.assertEqual(pr_res["github_sync"], "PR_PENDING")

        # Now restore push and fail SSH to test VM unavailable.
        syncer._run_git = orig_run_git
        syncer._run_ssh = lambda _cmd: subprocess.CompletedProcess(
            ["ssh"], 255, stdout="", stderr="ssh: connect to host networklab: Connection timed out"
        )
        vm_fail = await syncer.sync(force=True)
        self.assertEqual(vm_fail["github_sync"], "SYNCED")
        self.assertEqual(vm_fail["vm_sync"], "FAILED")


if __name__ == "__main__":
    unittest.main()
