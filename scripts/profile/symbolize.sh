#!/usr/bin/env bash
# Turn the frames of a crash report into functions and source lines (DX-98).
#
#     scripts/profile/symbolize.sh redis_server.log     # or: ... < report.txt
#
# The report prints each frame as "#<n> 0x<address> <binary>+0x<offset>",
# the offset from where the binary was loaded, so the names are found here,
# not in the crashing process. Run it on the machine that crashed, or where
# the same binaries are at the same paths. Uses llvm-symbolizer when it is on
# PATH, else addr2line (Linux) or atos (macOS). Other lines pass through.
set -euo pipefail

if command -v llvm-symbolizer >/dev/null 2>&1; then
    tool=llvm-symbolizer
elif command -v addr2line >/dev/null 2>&1; then
    tool=addr2line
elif command -v atos >/dev/null 2>&1; then
    tool=atos
else
    echo "error: no symbolizer: install llvm-symbolizer, addr2line or atos" >&2
    exit 1
fi

symbolize() { # <binary> <offset>
    case "$tool" in
    llvm-symbolizer) llvm-symbolizer --obj="$1" --demangle --inlines "$2" | sed '/^$/d' ;;
    addr2line) addr2line -e "$1" -f -C -i "$2" | paste - - ;;
    atos) atos -o "$1" "$2" ;;
    esac
}

frame='^#[0-9]+ 0x[0-9a-f]+ (.+)\+(0x[0-9a-f]+)$'
while IFS= read -r line; do
    echo "$line"
    if [[ $line =~ $frame ]]; then
        binary=${BASH_REMATCH[1]}
        offset=${BASH_REMATCH[2]}
        if [ -r "$binary" ]; then
            symbolize "$binary" "$offset" | sed 's/^/      /' || true
        fi
    fi
done < "${1:-/dev/stdin}"
