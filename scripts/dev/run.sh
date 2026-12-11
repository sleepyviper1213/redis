#!/usr/bin/env bash
# Start the server from a preset's build tree.
#
#   scripts/dev/run.sh [workflow-preset] [-- server args...]
#   scripts/dev/run.sh x86_64-linux-gnu-gcc-release -- --port 6380 --log-level info
set -euo pipefail
cd "$(dirname "$0")/../.."
source scripts/common.sh

resolve_preset "${1:-x86_64-linux-gnu-gcc-relwithdebinfo}" || exit 1
PRESET="$CONFIGURE_PRESET"
shift $(( $# < 1 ? $# : 1 ))
[ "${1:-}" = "--" ] && shift

SERVER="$(locate_binary "$PRESET" "$CONFIG" redis_server)"
exec "$SERVER" --log-level trace "$@"
