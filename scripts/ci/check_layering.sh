#!/usr/bin/env bash
# Fail if a module includes a header from a module above it
# (src/CMakeLists.txt: server -> common -> core). Include paths are rooted at
# src/, so the compiler would accept an upward include; this check does not.
#
#     scripts/ci/check_layering.sh
set -euo pipefail
cd "$(dirname "$0")/../.."

# module: modules it may include (besides itself)
declare -A allowed=(
    [core]=""
    [common]="core"
    [server]="common core"
    [app]="server common core"
)
all="core common server app"
status=0

for module in "${!allowed[@]}"; do
    for other in $all; do
        [ "$other" = "$module" ] && continue
        case " ${allowed[$module]} " in *" $other "*) continue ;; esac
        found=$(grep -rnE "^[[:space:]]*#[[:space:]]*include[[:space:]]+\"$other/" "src/$module" \
            --include='*.cpp' --include='*.hpp' --include='*.tpp' || true)
        if [ -n "$found" ]; then
            echo "src/$module must not include $other/:" >&2
            echo "$found" >&2
            status=1
        fi
    done
done

# The src/<module>.hpp umbrella headers sit with their module.
for module in core common server; do
    [ -f "src/$module.hpp" ] || continue
    for other in $all; do
        [ "$other" = "$module" ] && continue
        case " ${allowed[$module]} " in *" $other "*) continue ;; esac
        if grep -nE "^[[:space:]]*#[[:space:]]*include[[:space:]]+\"$other/" "src/$module.hpp" >&2; then
            echo "src/$module.hpp must not include $other/" >&2
            status=1
        fi
    done
done

[ "$status" -eq 0 ] && echo "layering: server -> common -> core holds"
exit "$status"
