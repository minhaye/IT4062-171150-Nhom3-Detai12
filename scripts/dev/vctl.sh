#!/usr/bin/env bash
# Entrypoint Linux duy nhất: logic Git, build, test và log ở trong VM.
# Windows chỉ dùng ssh/scp để gọi hoặc chuyển tệp.
set -euo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"

usage() {
    printf '%s\n' 'Usage: scripts/dev/vctl.sh {status|export|test|apply-test FILE.patch}' >&2
    exit 2
}

case "${1:-}" in
    status)
        [[ $# -eq 1 ]] || usage
        exec bash "$SCRIPT_DIR/vctl-sync.sh" status
        ;;
    export)
        [[ $# -eq 1 ]] || usage
        exec bash "$SCRIPT_DIR/vctl-sync.sh" export
        ;;
    test)
        [[ $# -eq 1 ]] || usage
        exec bash "$SCRIPT_DIR/vctl-flow.sh" test
        ;;
    apply-test)
        [[ $# -eq 2 ]] || usage
        exec bash "$SCRIPT_DIR/vctl-flow.sh" apply-test "$2"
        ;;
    *) usage ;;
esac
