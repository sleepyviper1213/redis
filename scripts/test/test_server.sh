#!/usr/bin/env bash
# Run the integration suite against a freshly started server.
#
#   scripts/test/test_server.sh [workflow-preset] [port]
#
# Extra server options can be passed in SERVER_ARGS, e.g. to run the same suite
# with several I/O threads:
#   SERVER_ARGS="--io-threads 4" scripts/test/test_server.sh
#
# The server is then stopped with SIGTERM and must exit cleanly, with nothing
# from a sanitizer on its stderr: with a sanitizer preset, a race or a leak in
# the server fails the run.
#
# Unit tests need no server and run through CTest instead:
#   ctest --preset x86_64-linux-gnu-gcc-relwithdebinfo
set -euo pipefail
cd "$(dirname "$0")/../.."
source scripts/common.sh

resolve_preset "${1:-x86_64-linux-gnu-gcc-relwithdebinfo}" || exit 1
PRESET="$CONFIGURE_PRESET"
PORT="${2:-6380}"

SERVER="$(locate_binary "$PRESET" "$CONFIG" redis_server)"
TESTS="$(locate_binary "$PRESET" "$CONFIG" redis_integration_test)"
WORKDIR="$(mktemp -d)"

# shellcheck disable=SC2086 # SERVER_ARGS is a list of words
start_server "$SERVER" "$PORT" "$WORKDIR" ${SERVER_ARGS:-}
trap 'kill "$SERVER_PID" 2>/dev/null || true' EXIT

echo "Running $TESTS against $SERVER on port $PORT ${SERVER_ARGS:-}"
export REDIS_TEST_SERVER_BIN="$SERVER"
if ! REDIS_TEST_PORT="$PORT" "$TESTS" --order rand; then
    echo "Integration tests failed. Server log: $WORKDIR/redis_server.log" >&2
    # A sanitizer reports on the server's stderr, and a crash ends the server:
    # without these the failure says only that the connection was refused.
    if kill -0 "$SERVER_PID" 2>/dev/null; then
        echo "The server is still running." >&2
    else
        echo "The server has exited." >&2
    fi
    echo "--- server stderr ---" >&2
    symbolize_file "$WORKDIR/server.stderr" 80 >&2
    echo "--- server log ---" >&2
    symbolize_file "$WORKDIR/redis_server.log" 30 >&2
    exit 1
fi
stop_server "$WORKDIR"
