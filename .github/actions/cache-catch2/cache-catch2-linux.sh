#!/bin/sh
set -eu

single_line() {
    printf '%s' "$1" | tr '\r\n' '  ' | sed 's/[[:space:]][[:space:]]*/ /g'
}

write_manifest() {
    compiler_path=$(command -v "$CATCH2_COMPILER") || {
        echo "Compiler not found: $CATCH2_COMPILER" >&2
        exit 1
    }
    compiler_version=$("$compiler_path" --version 2>&1) || {
        echo "Could not query compiler version: $compiler_path" >&2
        exit 1
    }
    compiler_version=$(single_line "$compiler_version")

    if [ -f /etc/os-release ]; then
        . /etc/os-release
    else
        ID=unknown
        VERSION_ID=unknown
    fi
    if [ -f /etc/alpine-release ]; then
        libc=$(apk info -v musl | tr '\n' ' ')
    else
        libc=$(ldd --version 2>&1 | head -n 1)
    fi
    cmake_version=$(cmake --version | head -n 1)
    ninja_version=$(ninja --version 2>/dev/null || printf 'not-installed')

    manifest_path=$CATCH2_CURRENT_MANIFEST
    mkdir -p "$(dirname "$manifest_path")"
    {
        printf 'workflow=%s\n' "$CATCH2_WORKFLOW"
        printf 'job=%s\n' "$CATCH2_JOB"
        printf 'runner=%s/%s\n' "${RUNNER_OS:-unknown}" "${RUNNER_ARCH:-unknown}"
        printf 'image=%s/%s\n' "${ImageOS:-unknown}" "${ImageVersion:-unknown}"
        printf 'os=%s/%s\n' "${ID:-unknown}" "${VERSION_ID:-unknown}"
        printf 'architecture=%s\n' "$(uname -m)"
        printf 'libc=%s\n' "$(single_line "$libc")"
        printf 'cmake=%s\n' "$(single_line "$cmake_version")"
        printf 'ninja=%s\n' "$(single_line "$ninja_version")"
        printf 'compiler-command=%s\n' "$CATCH2_COMPILER"
        printf 'compiler-path=%s\n' "$compiler_path"
        printf 'compiler-version=%s\n' "$compiler_version"
        printf 'build-directory=%s\n' "$CATCH2_BUILD_DIRECTORY"
        printf 'build-type=%s\n' "$CATCH2_BUILD_TYPE"
        printf 'compiler-config=%s\n' "$(single_line "$CATCH2_CONFIG")"
        printf 'flags=%s\n' "$(single_line "${CFLAGS:-}|${CXXFLAGS:-}|${LDFLAGS:-}")"
        printf 'build-input-hash=%s\n' "$CATCH2_BUILD_INPUT_HASH"
    } > "$manifest_path"

    hash=$(sha256sum "$manifest_path")
    hash=${hash%% *}
    printf 'hash=%s\n' "$hash" >> "$GITHUB_OUTPUT"
}

report_cache_miss() {
    current_manifest=$CATCH2_CURRENT_MANIFEST
    previous_manifest=$CATCH2_PREVIOUS_MANIFEST
    matched_key=${CATCH2_PREVIOUS_MANIFEST_KEY:-none}

    if [ ! -f "$previous_manifest" ]; then
        reason="No earlier per-job manifest was restored (first run or expired cache)."
    else
        changed_fields=$(awk -F= '
            NR == FNR { previous[$1] = substr($0, index($0, "=") + 1); next }
            {
                value = substr($0, index($0, "=") + 1)
                if (!($1 in previous) || previous[$1] != value) {
                    if (changed) printf ", "
                    printf "%s", $1
                    changed = 1
                }
            }
        ' "$previous_manifest" "$current_manifest")

        if [ -n "$changed_fields" ]; then
            reason="Changed fingerprint fields: $changed_fields. Previous manifest cache: $matched_key."
        else
            reason="Fingerprint fields are unchanged, but the exact Catch2 entry was unavailable (evicted, expired, or cache scope differed). Previous manifest cache: $matched_key."
        fi
    fi

    printf 'reason=%s\n' "$reason" >> "$GITHUB_OUTPUT"
    printf '::warning title=Catch2 cache miss::%s\n' "$reason"
}

case "${1:-}" in
    fingerprint) write_manifest ;;
    report-miss) report_cache_miss ;;
    *) echo "Usage: $0 fingerprint|report-miss" >&2; exit 2 ;;
esac
