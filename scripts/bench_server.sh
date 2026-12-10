#!/usr/bin/env bash
# Run redis-benchmark against redis_server (and optionally a reference
# redis-server) and print redis-benchmark's own report: its --csv line holds the
# rate and the latency (avg, min, p50, p95, p99, max) of each test. Nothing is
# parsed or aggregated here.
#
#   scripts/bench_server.sh [workflow-preset] [port]
#
# What the script adds to a bare redis-benchmark:
#   * it starts the servers, with the same conditions (the reference runs on
#     REF_PORT, default 6382, with persistence off and a throwaway directory,
#     so it starts empty like redis_server);
#   * every scenario runs RUNS rounds (default 2), and the servers take turns:
#     the order flips on each round, so a noisy VM disturbs both alike;
#   * SERVER_CPUS and CLIENT_CPUS (taskset CPU lists, e.g. 0-1 and 2-3) pin the
#     servers and redis-benchmark to separate CPUs; unset by default.
#
# SCENARIOS picks what runs: group names and scenario names, space-separated.
#   headline (default)  clients latency pipeline keyspace mset mget
#   sets                sinter spop churn
#   saturate            saturate
#   all                 every scenario below, in this order
# e.g. SCENARIOS="clients latency", SCENARIOS="headline sets", SCENARIOS=all.
# An unknown name stops the script before any server starts.
#
# Scenarios (the same commands as running redis-benchmark by hand):
#   clients   SET, 50 clients, no pipelining
#   saturate  SET, SATURATE_CLIENTS (500) clients: more than the server takes
#   latency   SET, 1 client, one round trip at a time
#   pipeline  SET, 50 clients, 16 commands per batch
#   keyspace  SET then GET over KEYSPACE (2000000) random keys, 16 per batch:
#             too big for the CPU caches, so every lookup misses
#   mset      MSET of 10 random keys per command (redis-benchmark's own test)
#   mget      MGET of MULTI_KEYS (10) random keys per command; not one of
#             redis-benchmark's tests, so a custom command, run after keyspace
#   sinter    SINTER of two sets of ~SINTER_MEMBERS (200000) random members,
#             1 client; the sets are filled first with SADD (the RSS and
#             used_memory the two sets add are printed as "sets memory")
#   spop      SPOP of a random member from a set of ~SPOP_MEMBERS (400000), 1
#             client
#   churn     SADD of new members and SPOP at the same time (two client
#             processes) on a set of ~CHURN_MEMBERS (100000)
#
# Comparing builds of redis_server in one job: SERVER_BINARY (instead of the one
# found from the preset) and ALT_SERVERS, space-separated label=path pairs
# ("absl=alt/a convert=alt/b"; labels without spaces, ports from ALT_PORT,
# default 6383, upwards) are all benchmarked next to the reference, in the same
# rounds; SERVER_LABEL names the first in the report. This is how a change such
# as REDIS_SET_TABLE is compared: runner speed moves a rate by 2X between jobs.
#
# EXPORT_DIR=dir keeps the run: dir/bench-<preset>-<UTC time>/ gets report.txt (all
# the output, as printed) and meta.txt (chip, OS, commit, binary checksum, knobs).
#
# Knobs: RUNS, REQUESTS (200000), PIPE_REQUESTS (8000000, the pipeline and
# keyspace scenarios), MULTI_REQUESTS (2000000, mset and mget),
# SINTER_REQUESTS (3000), SPOP_MEMBERS (400000), SPOP_REQUESTS (20000), CHURN_MEMBERS (100000), CHURN_REQUESTS (200000), SATURATE_REQUESTS (2000000), THREADS (redis-benchmark
# --threads, default 1), SERVER_ARGS (e.g. "--io-threads 4"), REF_SERVER (e.g.
# REF_SERVER=redis-server).
#
# With --threads redis-benchmark seems to time a run in 250 ms ticks, so a run
# must last seconds for the rate to mean anything: identical rates across
# rounds mean the runs were too short.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/common.sh

resolve_preset "${1:-x86_64-linux-gnu-gcc-release}" || exit 1
PRESET="$CONFIGURE_PRESET"
PORT="${2:-6381}"
RUNS="${RUNS:-2}"
REQUESTS="${REQUESTS:-200000}"

# SCENARIOS: expand the groups, reject unknown names, then want <name> asks
# whether a scenario was picked.
ALL_SCENARIOS="clients saturate latency pipeline keyspace mset mget sinter spop churn"
WANTED=" "
for name in ${SCENARIOS:-headline}; do
    case "$name" in
        headline) WANTED+="clients latency pipeline keyspace mset mget " ;;
        sets)     WANTED+="sinter spop churn " ;;
        all)      WANTED+="$ALL_SCENARIOS " ;;
        *)
            if [[ " $ALL_SCENARIOS " != *" $name "* ]]; then
                echo "unknown scenario or group '$name' (groups: headline sets saturate all; scenarios: $ALL_SCENARIOS)" >&2
                exit 1
            fi
            WANTED+="$name "
            ;;
    esac
done
want() { [[ "$WANTED" == *" $1 "* ]]; }
PIPE_REQUESTS="${PIPE_REQUESTS:-8000000}"
KEYSPACE="${KEYSPACE:-2000000}"
MULTI_KEYS="${MULTI_KEYS:-10}"
MULTI_REQUESTS="${MULTI_REQUESTS:-2000000}"
SINTER_MEMBERS="${SINTER_MEMBERS:-200000}"
SINTER_REQUESTS="${SINTER_REQUESTS:-3000}"
SPOP_MEMBERS="${SPOP_MEMBERS:-400000}"
SPOP_REQUESTS="${SPOP_REQUESTS:-20000}"
CHURN_MEMBERS="${CHURN_MEMBERS:-100000}"
CHURN_REQUESTS="${CHURN_REQUESTS:-200000}"
SATURATE_CLIENTS="${SATURATE_CLIENTS:-500}"
SATURATE_REQUESTS="${SATURATE_REQUESTS:-2000000}"
REF_SERVER="${REF_SERVER:-}"
REF_PORT="${REF_PORT:-6382}"
ALT_SERVERS="${ALT_SERVERS:-}"
ALT_PORT="${ALT_PORT:-6383}"
THREADS="${THREADS:-1}"
# Empty for the default. The "${array[@]+...}" expansions keep bash 3.2 (macOS's
# /bin/bash) from calling an empty array "unbound" under set -u.
CLIENT_THREADS=()
if [[ "$THREADS" -gt 1 ]]; then CLIENT_THREADS=(--threads "$THREADS"); fi

SERVER_PIN=()
CLIENT_PIN=()
if [[ -n "${SERVER_CPUS:-}${CLIENT_CPUS:-}" ]]; then
    command -v taskset >/dev/null ||
        { echo "error: SERVER_CPUS/CLIENT_CPUS need taskset" >&2; exit 1; }
    if [[ -n "${SERVER_CPUS:-}" ]]; then SERVER_PIN=(taskset -c "$SERVER_CPUS"); fi
    if [[ -n "${CLIENT_CPUS:-}" ]]; then CLIENT_PIN=(taskset -c "$CLIENT_CPUS"); fi
fi

command -v redis-benchmark >/dev/null ||
    { echo "error: redis-benchmark not found in PATH" >&2; exit 1; }

SERVER="${SERVER_BINARY:-$(locate_binary "$PRESET" "$CONFIG" redis_server)}"

# EXPORT_DIR: copy everything printed from here on into report.txt.
if EXPORT_PATH="$(BINARY="$SERVER" export_dir bench "$PRESET")" && [[ -n "$EXPORT_PATH" ]]; then
    exec > >(tee "$EXPORT_PATH/report.txt") 2>&1
    echo "exporting to $EXPORT_PATH"
fi
WORKDIR="$(mktemp -d)"

# Cap the server at error level: logging would skew the numbers.
${SERVER_PIN[@]+"${SERVER_PIN[@]}"} "$SERVER" --port "$PORT" \
    --log-level error --log-file "$WORKDIR/server.log" \
    --dump "$WORKDIR/dump.snap" ${SERVER_ARGS:-} >/dev/null 2>&1 &
SERVER_PID=$!
ALT_LABELS=()
ALT_PORTS=()
ALT_PIDS=()
alt_port="$ALT_PORT"
for entry in $ALT_SERVERS; do
    alt_label="${entry%%=*}"
    alt_path="${entry#*=}"
    [[ -x "$alt_path" ]] ||
        { echo "error: ALT_SERVERS: $alt_path is not executable" >&2; exit 1; }
    mkdir "$WORKDIR/alt-$alt_label"
    ${SERVER_PIN[@]+"${SERVER_PIN[@]}"} "$alt_path" --port "$alt_port" \
        --log-level error --log-file "$WORKDIR/alt-$alt_label.log" \
        --dump "$WORKDIR/alt-$alt_label/dump.snap" ${SERVER_ARGS:-} \
        >/dev/null 2>&1 &
    ALT_LABELS+=("$alt_label")
    ALT_PORTS+=("$alt_port")
    ALT_PIDS+=("$!")
    alt_port=$((alt_port + 1))
done
REF_PID=""
if [[ -n "$REF_SERVER" ]]; then
    command -v "$REF_SERVER" >/dev/null ||
        { echo "error: $REF_SERVER not found in PATH" >&2; exit 1; }
    mkdir "$WORKDIR/ref"
    # No snapshots or AOF: a background save would disturb the measurement.
    ${SERVER_PIN[@]+"${SERVER_PIN[@]}"} "$REF_SERVER" --port "$REF_PORT" \
        --save "" --appendonly no \
        --dir "$WORKDIR/ref" --logfile "$WORKDIR/ref.log" >/dev/null 2>&1 &
    REF_PID=$!
fi
cleanup() {
    local status=$?
    if [[ $status -ne 0 ]]; then
        # A reset connection usually means the server died: say so, and show
        # its log before the work directory is removed.
        if kill -0 "$SERVER_PID" 2>/dev/null; then
            echo "note: the server is still running (it closed the connection)" >&2
        else
            echo "error: the server exited during the run" >&2
        fi
        echo "--- last server log lines ---" >&2
        tail -n 20 "$WORKDIR/server.log" >&2 2>/dev/null || true
    fi
    local pid
    for pid in "$SERVER_PID" ${ALT_PIDS[@]+"${ALT_PIDS[@]}"} $REF_PID; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    rm -rf "$WORKDIR"
}
trap cleanup EXIT

wait_for_port() {
    local port="$1"
    for _ in $(seq 1 50); do
        redis-benchmark -p "$port" -t ping -n 1 -q >/dev/null 2>&1 && return 0
        sleep 0.1
    done
    echo "error: nothing is listening on port $port" >&2
    return 1
}

SERVER_NAMES=("${SERVER_LABEL:-redis_server} ${SERVER_ARGS:-}")
SERVER_PORTS=("$PORT")
for ((i = 0; i < ${#ALT_LABELS[@]}; i++)); do
    SERVER_NAMES+=("redis_server (${ALT_LABELS[i]}) ${SERVER_ARGS:-}")
    SERVER_PORTS+=("${ALT_PORTS[i]}")
done
if [[ -n "$REF_SERVER" ]]; then
    SERVER_NAMES+=("reference server: $("$REF_SERVER" --version)")
    SERVER_PORTS+=("$REF_PORT")
fi

# bench <scenario> <redis-benchmark args...>: RUNS rounds; each round runs
# redis-benchmark once per server, in the opposite order to the round before,
# and prints its --csv report (quotes and carriage returns removed).
bench() {
    local scenario="$1"
    shift
    local round i order
    for round in $(seq 1 "$RUNS"); do
        order=()
        if (( round % 2 == 0 )); then
            for ((i = ${#SERVER_PORTS[@]} - 1; i >= 0; i--)); do order+=("$i"); done
        else
            for i in "${!SERVER_PORTS[@]}"; do order+=("$i"); done
        fi
        for i in "${order[@]}"; do
            echo "== $scenario | ${SERVER_NAMES[i]} | round $round =="
            ${CLIENT_PIN[@]+"${CLIENT_PIN[@]}"} \
                redis-benchmark -p "${SERVER_PORTS[i]}" --csv "$@" | tr -d '\r"'
        done
    done
}

# Wait for every server first: the scenarios start straight away.
for port in "${SERVER_PORTS[@]}"; do wait_for_port "$port"; done

echo "$REQUESTS requests ($PIPE_REQUESTS pipelined), $RUNS rounds, $THREADS client threads"

if want clients; then bench clients -t set -n "$REQUESTS" -c 50; fi
if want saturate; then
    bench saturate -t set -n "$SATURATE_REQUESTS" -c "$SATURATE_CLIENTS" \
        ${CLIENT_THREADS[@]+"${CLIENT_THREADS[@]}"}
fi
if want latency; then bench latency -t set -n "$((REQUESTS / 2))" -c 1; fi
if want pipeline; then
    bench pipeline -t set -n "$PIPE_REQUESTS" -P 16 \
        ${CLIENT_THREADS[@]+"${CLIENT_THREADS[@]}"}
fi

# redis-benchmark runs SET before GET, so GET reads back what SET stored.
if want keyspace; then
    bench keyspace -t set,get -n "$PIPE_REQUESTS" -r "$KEYSPACE" -P 16 \
        ${CLIENT_THREADS[@]+"${CLIENT_THREADS[@]}"}
fi
if want mset; then
    bench mset -t mset -n "$MULTI_REQUESTS" -r "$KEYSPACE" -P 16 \
        ${CLIENT_THREADS[@]+"${CLIENT_THREADS[@]}"}
fi

# MGET is not one of redis-benchmark's tests: a custom command, MULTI_KEYS random
# keys each (every __rand_int__ is replaced separately).
MGET_ARGS=(MGET)
for ((k = 0; k < MULTI_KEYS; k++)); do MGET_ARGS+=("key:__rand_int__"); done
if want mget; then
    bench mget -n "$MULTI_REQUESTS" -r "$KEYSPACE" -P 16 \
        ${CLIENT_THREADS[@]+"${CLIENT_THREADS[@]}"} "${MGET_ARGS[@]}"
fi

# rss_kib <pid> and used_bytes <port>: what bench_memory.sh reads (VmRSS from
# /proc, INFO used_memory); 0 where /proc or redis-cli is missing.
rss_kib() { awk '/^VmRSS:/ { print $2 }' "/proc/$1/status" 2>/dev/null || echo 0; }
used_bytes() {
    redis-cli -p "$1" INFO memory 2>/dev/null | tr -d '\r' |
        awk -F: '$1 == "used_memory" { print $2 }'
}

# fill_sets <port> <member-draws> <set>...: one SADD run per set, members drawn
# at random from KEYSPACE (duplicates collapse, so a set ends a little smaller).
fill_sets() {
    local port="$1" draws="$2" set
    shift 2
    for set in "$@"; do
        ${CLIENT_PIN[@]+"${CLIENT_PIN[@]}"} \
            redis-benchmark -p "$port" -q -n "$draws" -r "$KEYSPACE" -P 16 \
            SADD "$set" "member:__rand_int__" >/dev/null
    done
}

# Two sets of about SINTER_MEMBERS members each, drawn from the same KEYSPACE
# members, so they share about SINTER_MEMBERS^2 / KEYSPACE (~18k of ~190k with
# the defaults): the work is the probing, not the reply. What the two sets add
# to RSS and to used_memory is printed too: the keyspace scenarios above left
# millions of keys behind, so only the difference means anything.
SERVER_PIDS=("$SERVER_PID")
for pid in ${ALT_PIDS[@]+"${ALT_PIDS[@]}"}; do SERVER_PIDS+=("$pid"); done
if [[ -n "$REF_SERVER" ]]; then SERVER_PIDS+=("$REF_PID"); fi
for i in "${!SERVER_PORTS[@]}"; do
    want sinter || break
    rss_before=$(rss_kib "${SERVER_PIDS[i]}")
    used_before=$(used_bytes "${SERVER_PORTS[i]}")
    fill_sets "${SERVER_PORTS[i]}" "$SINTER_MEMBERS" sinter:a sinter:b
    echo "== sets memory | ${SERVER_NAMES[i]} | two sets of ~$SINTER_MEMBERS members =="
    echo "rss_delta_mib,used_memory_delta_mib"
    awk -v r0="$rss_before" -v r1="$(rss_kib "${SERVER_PIDS[i]}")" \
        -v u0="${used_before:-0}" -v u1="$(used_bytes "${SERVER_PORTS[i]}")" \
        'BEGIN { if (r0 + r1 > 0) printf "%.1f,", (r1 - r0) / 1024; else printf "n/a,"
                 printf "%.1f
", (u1 - u0) / 1048576 }'
done
if want sinter; then bench sinter -n "$SINTER_REQUESTS" -c 1 SINTER sinter:a sinter:b; fi

# SPOP takes a random member out of a set of about SPOP_MEMBERS: O(1) in Redis;
# the flat Set table has no buckets to pick from and walks to a random index.
# The set is filled once, so it shrinks by about SPOP_REQUESTS / SPOP_MEMBERS in
# each round: keep the requests small against the members.
if want spop; then
    for port in "${SERVER_PORTS[@]}"; do fill_sets "$port" "$SPOP_MEMBERS" spop:s; done
    bench spop -n "$SPOP_REQUESTS" -c 1 SPOP spop:s
fi

# SADD and SPOP together on one set: a queue or a pool that is filled and drained
# at once. The two redis-benchmark processes run side by side, so the table has
# to take inserts and random removals interleaved; the max latency column shows a
# regrowth pause or a conversion stall. Same alternating order as bench().
if want churn; then
for port in "${SERVER_PORTS[@]}"; do fill_sets "$port" "$CHURN_MEMBERS" churn:s; done
for round in $(seq 1 "$RUNS"); do
    order=()
    if (( round % 2 == 0 )); then
        for ((i = ${#SERVER_PORTS[@]} - 1; i >= 0; i--)); do order+=("$i"); done
    else
        for i in "${!SERVER_PORTS[@]}"; do order+=("$i"); done
    fi
    for i in "${order[@]}"; do
        echo "== churn | ${SERVER_NAMES[i]} | round $round =="
        adds="$(mktemp)"
        ${CLIENT_PIN[@]+"${CLIENT_PIN[@]}"} \
            redis-benchmark -p "${SERVER_PORTS[i]}" --csv -n "$CHURN_REQUESTS" -c 1 \
            -r "$KEYSPACE" SADD churn:s "new:__rand_int__" >"$adds" &
        adder=$!
        ${CLIENT_PIN[@]+"${CLIENT_PIN[@]}"} \
            redis-benchmark -p "${SERVER_PORTS[i]}" --csv -n "$CHURN_REQUESTS" -c 1 \
            SPOP churn:s | tr -d '\r"'
        # Only the SADD run: a bare wait would also wait for the servers.
        wait "$adder"
        tr -d '\r"' <"$adds"
        rm -f "$adds"
    done
done
fi
