#!/usr/bin/env bash
# Công cụ trao đổi snapshot/patch cho code repository IT4062 Topic 12.
# Đặt tại: ~/IT4062/project/scripts/dev/vctl-sync.sh
set -euo pipefail

ROOT="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)"
TRANSFER_DIR="$HOME/IT4062/host-file"
ZIP_NAME="IT4062_Topic12_Code_snapshot.zip"

usage() {
    echo "Dùng: $0 export | apply <ten-file.patch> [--allow-dirty] | status" >&2
    exit 2
}

show_status() {
    echo "Repository: $ROOT"
    echo "Branch: $(git -C "$ROOT" branch --show-current)"
    echo "HEAD: $(git -C "$ROOT" log -1 --oneline)"
    git -C "$ROOT" status --short
}

case "${1:-}" in
    export)
        mkdir -p "$TRANSFER_DIR"
        show_status
        # Python zipfile đọc danh sách Git -z, xử lý cả tên file có khoảng trắng.
        # Giữ các file source đã track và chưa track, bỏ file bị Git ignore.
        VCTL_ROOT="$ROOT" VCTL_ZIP="$TRANSFER_DIR/$ZIP_NAME" python3 - <<'PY'
import os
import pathlib
import subprocess
import zipfile

root = pathlib.Path(os.environ['VCTL_ROOT']).resolve()
out = pathlib.Path(os.environ['VCTL_ZIP'])
tmp = out.with_name(out.name + '.tmp')
allowed = ['Makefile', 'README.md', '.gitignore', '.github',
           'include', 'src', 'tests', 'docs', 'scripts']

def git(*args):
    return subprocess.check_output(['git', '-C', str(root), *args])

def safe_to_export(rel: pathlib.PurePosixPath) -> bool:
    # Phòng trường hợp secret bị đưa nhầm vào các thư mục source/docs.
    parts = [p.lower() for p in rel.parts]
    name = parts[-1]
    if name.startswith('.env') or name in {'pairs.tsv', 'id_rsa', 'id_ed25519'}:
        return False
    if rel.suffix.lower() in {'.pem', '.key', '.p12', '.pfx'}:
        return False
    return not any(p in {'__pycache__', '.git', 'build'} for p in parts)

file_names = git('ls-files', '--cached', '--others', '--exclude-standard',
                 '-z', '--', *allowed).split(b'\0')
status = git('status', '--short').decode('utf-8', errors='replace')
branch = git('branch', '--show-current').decode().strip()
revision = git('rev-parse', 'HEAD').decode().strip()
metadata = (f'branch: {branch}\nhead: {revision}\n'
            f'working_tree_status:\n{status or "(clean)\n"}')

count = 0
try:
    with zipfile.ZipFile(tmp, 'w', compression=zipfile.ZIP_DEFLATED,
                         compresslevel=6) as zf:
        zf.writestr('SNAPSHOT_INFO.txt', metadata)
        for raw in file_names:
            if not raw:
                continue
            rel_str = os.fsdecode(raw)
            rel = pathlib.PurePosixPath(rel_str)
            if rel.is_absolute() or '..' in rel.parts or not safe_to_export(rel):
                continue
            path = root / rel_str
            # Không theo symlink ra ngoài repository.
            if path.is_symlink() or not path.is_file():
                continue
            zf.write(path, arcname=rel.as_posix())
            count += 1
    os.replace(tmp, out)
except BaseException:
    tmp.unlink(missing_ok=True)
    raise
print(f'SNAPSHOT: {out} | files={count} | bytes={out.stat().st_size}')
with zipfile.ZipFile(out) as zf:
    if zf.testzip() is not None:
        raise SystemExit('ZIP integrity check failed')
print('ZIP integrity: OK')
PY
        ;;
    apply)
        [[ $# -ge 2 && $# -le 3 ]] || usage
        PATCH_NAME="$2"
        [[ "$PATCH_NAME" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*\.patch$ ]] || {
            echo "Tên patch không hợp lệ (chỉ dùng basename .patch)." >&2
            exit 2
        }
        ALLOW_DIRTY="${3:-}"
        [[ -z "$ALLOW_DIRTY" || "$ALLOW_DIRTY" == "--allow-dirty" ]] || usage
        PATCH="$TRANSFER_DIR/$PATCH_NAME"
        [[ -f "$PATCH" ]] || { echo "Không tìm thấy: $PATCH" >&2; exit 1; }
        BRANCH="$(git -C "$ROOT" branch --show-current)"
        [[ -n "$BRANCH" && "$BRANCH" != "main" ]] || {
            echo "Không apply trực tiếp trên main/detached HEAD. Hãy switch sang feature branch." >&2
            exit 1
        }
        echo "=== Trước khi apply ==="
        show_status
        # Chặn nếu đã có tracked changes, trừ khi chủ động cho phép.
        # Untracked files không bị xoá; git apply --check vẫn bắt file trùng.
        DIRTY="$(git -C "$ROOT" diff --name-only; git -C "$ROOT" diff --cached --name-only)"
        if [[ -n "$DIRTY" && "$ALLOW_DIRTY" != "--allow-dirty" ]]; then
            echo "Có tracked changes chưa chốt. Hãy review/commit/stash hoặc dùng -AllowDirty." >&2
            exit 1
        fi
        echo "=== Kiểm tra patch (không thay đổi file) ==="
        git -C "$ROOT" -c core.whitespace=cr-at-eol apply --check "$PATCH"
        echo "=== Áp dụng patch ==="
        git -C "$ROOT" -c core.whitespace=cr-at-eol apply "$PATCH"
        echo "=== Sau khi apply ==="
        git -C "$ROOT" status --short
        git -C "$ROOT" -c core.whitespace=cr-at-eol diff --check
        echo "APPLIED: $PATCH_NAME (chưa build/test/commit)"
        ;;
    status)
        show_status
        ;;
    *)
        usage
        ;;
esac
