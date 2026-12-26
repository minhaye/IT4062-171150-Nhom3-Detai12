"""Non-blocking, scoped GitHub and VM synchronization for motor_calibration.h."""

import asyncio
import logging
import os
from pathlib import Path
import shlex
import subprocess

LOG = logging.getLogger("vctl-bridge")

COMMIT_MESSAGE = "chore(calibration): update motor gain profile"


def _sanitize_error(text: str) -> str:
    cleaned = " ".join(str(text or "").strip().split())
    if len(cleaned) > 160:
        cleaned = cleaned[:157] + "..."
    return cleaned or "sync failed"


class CalibrationSynchronizer:
    """Commits and pushes ONLY motor_calibration.h and fast-forwards the VM working copy."""

    def __init__(
        self,
        repo_root: Path,
        calibration_rel_path: str = "firmware/ESP32_BLE_Car/motor_calibration.h",
        ssh_host: str = "",
        remote_repo: str = "",
        remote_name: str = "origin",
        enabled: bool = True,
        git_exe: str = "git",
        ssh_exe: str = "ssh",
        timeout_s: float = 15.0,
    ):
        self.repo_root = Path(repo_root)
        self.calibration_rel_path = calibration_rel_path.replace("\\", "/")
        self.ssh_host = (ssh_host or "").strip()
        self.remote_repo = (remote_repo or "").strip()
        self.remote_name = remote_name
        self.enabled = bool(enabled)
        self.git_exe = git_exe
        self.ssh_exe = ssh_exe
        self.timeout_s = float(timeout_s)

        self._lock = asyncio.Lock()
        self.dirty = False
        self.github_sync = "SYNCED" if self.enabled else "DISABLED"
        self.vm_sync = (
            "SYNCED" if (self.enabled and self.ssh_host and self.remote_repo) else "DISABLED"
        )
        self.sync_error = ""
        self.on_change = None

    def snapshot(self) -> dict:
        return {
            "github_sync": self.github_sync,
            "vm_sync": self.vm_sync,
            "sync_error": self.sync_error,
        }

    def mark_saved(self):
        if not self.enabled:
            self.github_sync = "DISABLED"
            self.vm_sync = "DISABLED"
            self.sync_error = ""
            return
        self.dirty = True
        self.github_sync = "PENDING"
        if self.ssh_host and self.remote_repo:
            self.vm_sync = "PENDING"
        self.sync_error = ""

    def _emit(self):
        if callable(self.on_change):
            self.on_change()

    def _run_git(self, *args):
        env = dict(os.environ)
        env["GIT_TERMINAL_PROMPT"] = "0"
        return subprocess.run(
            [self.git_exe, "-C", str(self.repo_root), *args],
            env=env,
            capture_output=True,
            text=True,
            timeout=self.timeout_s,
            check=False,
        )

    def _run_ssh(self, remote_cmd: str):
        return subprocess.run(
            [
                self.ssh_exe,
                "-o",
                "BatchMode=yes",
                "-o",
                "ConnectTimeout=8",
                self.ssh_host,
                remote_cmd,
            ],
            capture_output=True,
            text=True,
            timeout=self.timeout_s,
            check=False,
        )

    def _sync_blocking(self, force: bool = False) -> dict:
        if not self.enabled:
            return self.snapshot()

        # Refuse to operate if a merge/rebase/cherry-pick is active.
        git_dir = self.repo_root / ".git"
        for marker in ("MERGE_HEAD", "REBASE_HEAD", "CHERRY_PICK_HEAD", "rebase-merge", "rebase-apply"):
            if (git_dir / marker).exists():
                return {
                    "github_sync": "FAILED",
                    "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": f"git operation in progress ({marker})",
                }

        branch_res = self._run_git("symbolic-ref", "--short", "HEAD")
        if branch_res.returncode != 0 or not branch_res.stdout.strip():
            return {
                "github_sync": "FAILED",
                "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": "detached HEAD; refusing auto-sync",
            }
        branch = branch_res.stdout.strip()

        # Check calibration file modification status only; never touch unrelated dirty files.
        status_res = self._run_git("status", "--porcelain", "--", self.calibration_rel_path)
        if status_res.returncode != 0:
            return {
                "github_sync": "FAILED",
                "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": _sanitize_error(status_res.stderr or "git status failed"),
            }

        cal_dirty = bool(status_res.stdout.strip())
        if not cal_dirty and not self.dirty and not force:
            return self.snapshot()

        if cal_dirty:
            commit_res = self._run_git(
                "commit", "--only", "-m", COMMIT_MESSAGE, "--", self.calibration_rel_path
            )
            if commit_res.returncode != 0:
                return {
                    "github_sync": "FAILED",
                    "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": _sanitize_error(commit_res.stderr or commit_res.stdout),
                }
            tree_res = self._run_git("diff-tree", "--no-commit-id", "--name-only", "-r", "HEAD")
            changed = [line.strip().replace("\\", "/") for line in tree_res.stdout.splitlines() if line.strip()]
            if changed != [self.calibration_rel_path]:
                return {
                    "github_sync": "FAILED",
                    "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": "commit scope check failed",
                }

        fetch_res = self._run_git("fetch", self.remote_name, branch)
        if fetch_res.returncode != 0:
            return {
                "github_sync": "FAILED",
                "vm_sync": "PENDING" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": _sanitize_error(fetch_res.stderr or "remote unavailable"),
            }

        counts_res = self._run_git(
            "rev-list", "--left-right", "--count", f"HEAD...{self.remote_name}/{branch}"
        )
        if counts_res.returncode != 0:
            return {
                "github_sync": "FAILED",
                "vm_sync": "PENDING" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": _sanitize_error(counts_res.stderr or "branch divergence check failed"),
            }
        parts = counts_res.stdout.strip().split()
        if len(parts) != 2:
            return {
                "github_sync": "FAILED",
                "vm_sync": "PENDING" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": "unexpected rev-list output",
            }
        ahead, behind = int(parts[0]), int(parts[1])
        if behind > 0:
            return {
                "github_sync": "FAILED",
                "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                "sync_error": "non-fast-forward: remote ahead",
            }

        if ahead > 0:
            push_res = self._run_git("push", self.remote_name, branch)
            if push_res.returncode != 0:
                msg = (push_res.stderr or push_res.stdout or "").lower()
                if any(tok in msg for tok in ("protected branch", "gh006", "pull request", "required status")):
                    return {
                        "github_sync": "PR_PENDING",
                        "vm_sync": "PENDING" if (self.ssh_host and self.remote_repo) else "DISABLED",
                        "sync_error": _sanitize_error(push_res.stderr or push_res.stdout),
                    }
                return {
                    "github_sync": "FAILED",
                    "vm_sync": "PENDING" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": _sanitize_error(push_res.stderr or push_res.stdout),
                }

        local_head = self._run_git("rev-parse", "HEAD").stdout.strip()
        if not (self.ssh_host and self.remote_repo):
            return {"github_sync": "SYNCED", "vm_sync": "DISABLED", "sync_error": ""}

        repo_q = shlex.quote(self.remote_repo)
        branch_q = shlex.quote(branch)
        remote_q = shlex.quote(self.remote_name)
        cal_q = shlex.quote(self.calibration_rel_path)
        remote_cmd = (
            f"cd {repo_q} && "
            f"[ \"$(git symbolic-ref --short HEAD)\" = {branch_q} ] && "
            f"[ -z \"$(git status --porcelain -- {cal_q})\" ] && "
            f"git fetch {remote_q} {branch_q} && "
            f"git merge --ff-only {remote_q}/{branch_q} && "
            f"git rev-parse HEAD"
        )
        try:
            ssh_res = self._run_ssh(remote_cmd)
        except subprocess.TimeoutExpired:
            return {
                "github_sync": "SYNCED",
                "vm_sync": "FAILED",
                "sync_error": "vm sync timed out",
            }
        if ssh_res.returncode != 0:
            return {
                "github_sync": "SYNCED",
                "vm_sync": "FAILED",
                "sync_error": _sanitize_error(ssh_res.stderr or ssh_res.stdout or "vm ff-only failed"),
            }
        vm_head = (ssh_res.stdout.strip().splitlines() or [""])[-1].strip()
        if vm_head != local_head:
            return {
                "github_sync": "SYNCED",
                "vm_sync": "FAILED",
                "sync_error": "vm HEAD mismatch after ff-only merge",
            }
        return {"github_sync": "SYNCED", "vm_sync": "SYNCED", "sync_error": ""}

    async def sync(self, force: bool = False) -> dict:
        if not self.enabled:
            return self.snapshot()
        async with self._lock:
            self.github_sync = "SYNCING"
            if self.ssh_host and self.remote_repo:
                self.vm_sync = "SYNCING"
            self._emit()
            try:
                result = await asyncio.to_thread(self._sync_blocking, force)
            except subprocess.TimeoutExpired:
                result = {
                    "github_sync": "FAILED",
                    "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": "git/ssh command timed out",
                }
            except Exception as exc:
                result = {
                    "github_sync": "FAILED",
                    "vm_sync": "FAILED" if (self.ssh_host and self.remote_repo) else "DISABLED",
                    "sync_error": _sanitize_error(repr(exc)),
                }
            self.github_sync = result["github_sync"]
            self.vm_sync = result["vm_sync"]
            self.sync_error = result["sync_error"]
            if self.github_sync == "SYNCED" and self.vm_sync in ("SYNCED", "DISABLED"):
                self.dirty = False
            self._emit()
            return self.snapshot()
