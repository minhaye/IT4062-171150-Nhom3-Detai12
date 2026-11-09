#!/usr/bin/env bash
# IT4062: kiểm tra / áp dụng patch và chạy test; thông báo terminal ngắn gọn.
# Khi lỗi, log đầy đủ lưu ở ~/IT4062/host-file/vctl-last-check.log.
set -euo pipefail

ROOT="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)"
TRANSFER_DIR="$HOME/IT4062/host-file"
LOG="$TRANSFER_DIR/vctl-last-check.log"
mkdir -p "$TRANSFER_DIR"

fail() {
    printf 'FAIL %s | log=%s\n' "$1" "$LOG" >&2
    exit 1
}

# Mỗi lần chạy đều làm sạch log lỗi cũ để không gửi nhầm evidence.
: > "$LOG"

run_tests() {
    # Build sạch để -Werror có hiệu lực với mọi source, kể cả binary cũ.
    {
        printf '=== Git status ===\n'
        git -C "$ROOT" status --short
        printf '=== Toolchain, API, build, runtime tests ===\n'
        make -C "$ROOT" clean
        make -C "$ROOT" CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all test
    } >> "$LOG" 2>&1 || return 1
    return 0
}

case "${1:-}" in
    test)
        if run_tests; then
            COUNT="$(grep -c '^PASS ' "$LOG" || true)"
            rm -f "$LOG"
            printf 'PASS BUILD+TEST | suites=%s\n' "$COUNT"
        else
            fail BUILD_OR_TEST
        fi
        ;;
    apply-test)
        [[ $# -eq 2 ]] || fail ARGUMENTS
        NAME="$2"
        [[ "$NAME" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*\.patch$ ]] || fail INVALID_PATCH_NAME
        PATCH="$TRANSFER_DIR/$NAME"
        [[ -f "$PATCH" ]] || fail PATCH_NOT_FOUND
        BRANCH="$(git -C "$ROOT" branch --show-current)"
        [[ -n "$BRANCH" && "$BRANCH" != main ]] || fail REFUSE_MAIN
        # Mỗi patch cần checkpoint sạch; không bỏ qua tracked changes.
        [[ -z "$(git -C "$ROOT" diff --name-only)" ]] || fail DIRTY_TRACKED
        [[ -z "$(git -C "$ROOT" diff --cached --name-only)" ]] || fail DIRTY_STAGED

        if ! git -C "$ROOT" -c core.whitespace=cr-at-eol apply --check "$PATCH" >> "$LOG" 2>&1; then
            fail PATCH_CHECK
        fi
        if ! git -C "$ROOT" -c core.whitespace=cr-at-eol apply "$PATCH" >> "$LOG" 2>&1; then
            fail PATCH_APPLY
        fi
        if run_tests; then
            COUNT="$(grep -c '^PASS ' "$LOG" || true)"
            rm -f "$LOG"
            printf 'PASS APPLY+BUILD+TEST | %s | suites=%s\n' "$NAME" "$COUNT"
        else
            # Không rollback âm thầm: giữ nguyên source để debug.
            fail BUILD_OR_TEST_AFTER_APPLY
        fi
        ;;
    *)
        printf 'Usage: %s test | apply-test <filename.patch>\n' "$0" >&2
        exit 2
        ;;
esac
