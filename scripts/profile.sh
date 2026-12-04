#!/usr/bin/env bash
#
# profile.sh - text-only perf harness for lux2, mirroring the two VTune analyses
#              we have been using: "Microarchitecture Exploration" (TMA) and
#              "Threading". Produces flat text reports under scripts/results/.
#
# Why perf instead of VTune here: the lux2 binaries are built with DWARF and are
# not stripped, so perf resolves C++ symbols directly. VTune's symbol derivation
# has been unreliable on this build (-Og included); perf does not have that
# problem at paranoid=0.
#
# Usage:
#   scripts/profile.sh [analysis] [options] [-- extra lux2console args]
#
#   analysis : mae | threading | lock | record | all   (default: all)
#
# Options:
#   -s SCENE     scene .lxs to render   (default: test/glossy_test/glossy_test_sppm.lxs)
#   -t THREADS   lux2 --threads         (default: 56)
#   -d DURATION  stop after N seconds   (default: run the whole scene)
#   -o OUTDIR    results directory      (default: scripts/results/<analysis>-<ts>)
#   -F FREQ      sampling frequency Hz  (default: 997)
#   -g           use --call-graph dwarf (better C++ stacks, bigger data) [default]
#   -l           use LBR call-graphs     (cheap, shallower stacks)
#   -n           skip the NMI-watchdog hint
#   -h           help
#
# The render command mirrors the manual VTune invocation:
#   numactl --membind=0 --cpunodebind=0 --physcpubind=0-27,56-83 \
#       Debug/lux2console <scene> --render --threads N
#
set -euo pipefail

# --------------------------------------------------------------------------
# Paths / defaults
# --------------------------------------------------------------------------
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LUX2_BIN="${LUX2_BIN:-$REPO/Debug/lux2console}"
SCENE="$REPO/test/glossy_test/glossy_test_sppm.lxs"
THREADS=56
DURATION=""
FREQ=997
CALLGRAPH="dwarf"
NMI_HINT=1
ANALYSIS="all"

# NUMA pinning matching the manual runs (node0: cpus 0-27,56-83).
NUMA_ARGS=(--membind=0 --cpunodebind=0 --physcpubind=0-27,56-83)

usage() { sed -n '2,40p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0; }

# --------------------------------------------------------------------------
# Arg parse
# --------------------------------------------------------------------------
EXTRA_LUX=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        mae|threading|lock|record|all) ANALYSIS="$1"; shift ;;
        -s) SCENE="$2"; shift 2 ;;
        -t) THREADS="$2"; shift 2 ;;
        -d) DURATION="$2"; shift 2 ;;
        -o) OUTDIR="$2"; shift 2 ;;
        -F) FREQ="$2"; shift 2 ;;
        -g) CALLGRAPH="dwarf"; shift ;;
        -l) CALLGRAPH="lbr"; shift ;;
        -n) NMI_HINT=0; shift ;;
        -h|--help) usage ;;
        --) shift; EXTRA_LUX=("$@"); break ;;
        *) echo "unknown arg: $1" >&2; exit 2 ;;
    esac
done

TS="$(date +%Y%m%d-%H%M%S)"
OUTDIR="${OUTDIR:-$REPO/scripts/results/${ANALYSIS}-${TS}}"
mkdir -p "$OUTDIR"

# --------------------------------------------------------------------------
# Preflight
# --------------------------------------------------------------------------
have() { command -v "$1" >/dev/null 2>&1; }
have perf || { echo "perf not found in PATH" >&2; exit 1; }
[[ -x "$LUX2_BIN" ]] || { echo "lux2 binary not executable: $LUX2_BIN" >&2; exit 1; }
[[ -f "$SCENE" ]] || { echo "scene not found: $SCENE" >&2; exit 1; }

# oneAPI runtime is required to launch lux2.
if [[ -f /opt/intel/oneapi/setvars.sh ]]; then
    # shellcheck disable=SC1091
    source /opt/intel/oneapi/setvars.sh >/dev/null 2>&1 || true
fi

# NMI watchdog steals a counter and skews topdown; suggest disabling.
if [[ "$NMI_HINT" == "1" && -w /proc/sys/kernel/nmi_watchdog ]]; then
    if [[ "$(cat /proc/sys/kernel/nmi_watchdog 2>/dev/null || echo 0)" == "1" ]]; then
        echo "note: nmi_watchdog=1; for accurate topdown run:" >&2
        echo "        echo 0 | sudo tee /proc/sys/kernel/nmi_watchdog" >&2
    fi
fi

# The render command, shared by every analysis.
RENDER=("$LUX2_BIN" "$SCENE" --render --threads "$THREADS")
[[ ${#EXTRA_LUX[@]} -gt 0 ]] && RENDER+=("${EXTRA_LUX[@]}")
if have numactl; then
    RUN=(numactl "${NUMA_ARGS[@]}")
else
    echo "note: numactl not found; running unpinned" >&2
    RUN=()
fi

# Wrap with a wall-clock cap if requested.
run_capped() {
    local logfile="$1"; shift
    if [[ -n "$DURATION" ]]; then
        timeout --preserve-status -k 5 "$DURATION" "$@" >"$logfile" 2>&1 || true
    else
        "$@" >"$logfile" 2>&1
    fi
}

section() { echo; echo "############################################################"; echo "# $*"; echo "############################################################"; }

# --------------------------------------------------------------------------
# Analysis: Microarchitecture Exploration (TMA)
#   - perf stat --topdown : Level-1 tree (retiring / bad-spec / FE / BE)
#   - perf stat cache+mem : the specific counters behind the poor-retiring rows
#   - perf record/report  : which functions, sorted by self + caller/callee
# --------------------------------------------------------------------------
run_mae() {
    section "Microarchitecture Exploration (TMA)"

    # Level-1 topdown tree.
    echo ">>> topdown L1" | tee "$OUTDIR/mae_topdown.txt"
    perf stat --topdown -r1 "${RUN[@]}" "${RENDER[@]}" \
        >"$OUTDIR/mae_topdown.txt" 2>&1 || true
    sed -n '/Performance counter/,/^$/p' "$OUTDIR/mae_topdown.txt" | tail -n +1

    # The counters that explain the poor-retiring rows we saw in VTune:
    # L2 in/out (incl. useless HW prefetch), L3->DRAM misses, front-end.
    echo ">>> cache / memory counters" | tee "$OUTDIR/mae_cache.txt"
    # task-clock is what makes perf print the "CPUs utilized" line: total
    # CPU-seconds / wall-seconds. That number IS the ~85% cap question -- if it
    # equals RenderThreadPool::Count()/nproc, the cap is just thread count.
    perf stat \
        -e task-clock,cycles,instructions \
        -e l2_lines_in.all,l2_lines_out.useless_hwpf,l2_lines_out.non_silent \
        -e mem_load_l3_miss_retired.local_dram,mem_load_l3_miss_retired.remote_dram \
        -e frontend_retired.l1i_miss,frontend_retired.dsb_miss \
        "${RUN[@]}" "${RENDER[@]}" \
        >"$OUTDIR/mae_cache.txt" 2>&1 || true
    sed -n '/Performance counter/,/^$/p' "$OUTDIR/mae_cache.txt"
    grep -i "CPUs utilized" "$OUTDIR/mae_cache.txt" || true

    # Where the time actually goes: flat self-time, then caller/callee.
    local data="$OUTDIR/mae.data"
    echo ">>> recording (call-graph=$CALLGRAPH, freq=${FREQ}Hz) -> $data" >&2
    if [[ "$CALLGRAPH" == "lbr" ]]; then
        perf record -F "$FREQ" -g lbr -o "$data" "${RUN[@]}" "${RENDER[@]}" \
            >/dev/null 2>&1 || true
    else
        perf record -F "$FREQ" --call-graph dwarf,16384 -o "$data" \
            "${RUN[@]}" "${RENDER[@]}" >/dev/null 2>&1 || true
    fi

    echo ">>> flat profile (self, top 40)" | tee "$OUTDIR/mae_report.txt"
    perf report -i "$data" --sort symbol --percent-limit 0.1 \
        --no-children --stdio 2>/dev/null | head -60 | tee -a "$OUTDIR/mae_report.txt"

    echo ">>> caller/callee (inclusive, top 40)" | tee "$OUTDIR/mae_callers.txt"
    perf report -i "$data" --children --percent-limit 0.1 \
        --no-annotate --stdio 2>/dev/null | head -60 | tee -a "$OUTDIR/mae_callers.txt"

    # Per-function INSTRUCTION counts (VTune's "Instruction Count" column).
    # A cycles-only record cannot give these; sample the instructions event so
    # each symbol's share is proportional to retired instructions, not cycles.
    local idata="$OUTDIR/mae_inst.data"
    echo ">>> recording instructions event -> $idata" >&2
    perf record -e instructions -c 100003 -o "$idata" \
        "${RUN[@]}" "${RENDER[@]}" >/dev/null 2>&1 || true
    echo ">>> per-function instruction count (self, top 40)" | tee "$OUTDIR/mae_inst.txt"
    perf report -i "$idata" --sort symbol --percent-limit 0.1 \
        --no-children --stdio 2>/dev/null | head -60 | tee -a "$OUTDIR/mae_inst.txt"

    echo
    echo "To drill into one function's hot instructions:"
    echo "  perf annotate -i $data --symbol='<mangled-or-demangled name>'"
}

# --------------------------------------------------------------------------
# Analysis: Threading
#   - per-CPU utilization + context-switch churn (perf sched)
#   - CPU migration / wait time
#   - off-CPU vs on-CPU split via sched records
# --------------------------------------------------------------------------
run_threading() {
    section "Threading"

    local data="$OUTDIR/threading.data"
    echo ">>> recording scheduler events -> $data" >&2
    perf record -e sched:sched_switch,sched:sched_wakeup, \
perf:samples -o "$data" "${RUN[@]}" "${RENDER[@]}" >/dev/null 2>&1 || true

    # Per-CPU busy/idle and per-task run/wait/migrate summary.
    echo ">>> per-CPU utilization (busy% over the run)" | tee "$OUTDIR/thr_cpu.txt"
    perf sched timehist -i "$data" --summary 2>/dev/null \
        | tee "$OUTDIR/thr_cpu.txt"

    # Context-switch and migration counts per thread: high churn == contention
    # or oversubscription; the futex/spin symptoms we chased earlier show up as
    # huge wait_time on the worker threads.
    echo ">>> run/wait/migrate per task (top by wait)" | tee "$OUTDIR/thr_tasks.txt"
    perf sched timehist -i "$data" 2>/dev/null \
        | awk 'NR>3 && NF>6 {print}' \
        | sort -k7 -g -r 2>/dev/null | head -40 | tee "$OUTDIR/thr_tasks.txt"

    # On-CPU flat profile restricted to kernel scheduling paths, to size the
    # __schedule / _raw_spin_lock / futex overhead as a fraction of total.
    echo ">>> on-CPU self time, kernel scheduling paths" | tee "$OUTDIR/thr_kernel.txt"
    perf report -i "$data" --sort symbol --percent-limit 0.05 \
        --no-children --stdio 2>/dev/null \
        | grep -Ei "schedule|spin_lock|futex|machine_pause|syscall|mmap|page_fault|handle_mm" \
        | head -40 | tee -a "$OUTDIR/thr_kernel.txt"
}

# --------------------------------------------------------------------------
# Analysis: Lock contention (perf lock)
#   - addresses the futex / _raw_spin_lock rows directly
# --------------------------------------------------------------------------
run_lock() {
    section "Lock / contention"

    local data="$OUTDIR/lock.data"
    echo ">>> recording lock events -> $data" >&2
    perf record -k 1 -f -e 'syscalls:sys_enter_futex' \
        -e 'lock:contention_begin' -e 'lock:contention_end' \
        -o "$data" "${RUN[@]}" "${RENDER[@]}" >/dev/null 2>&1 || true

    echo ">>> futex wait aggregation by caller" | tee "$OUTDIR/lock_futex.txt"
    perf report -i "$data" --sort symbol --no-children --stdio 2>/dev/null \
        | head -40 | tee -a "$OUTDIR/lock_futex.txt"

    echo ">>> lock contention (if CONFIG_LOCK_STAT)" | tee "$OUTDIR/lock_stat.txt"
    perf lock report -i "$data" 2>&1 | head -30 | tee -a "$OUTDIR/lock_stat.txt" \
        || echo "(perf lock report unavailable: needs lock:* tracepoints)"
}

# --------------------------------------------------------------------------
# Analysis: record only (raw data for manual drill-down)
# --------------------------------------------------------------------------
run_record() {
    section "Record (raw)"
    local data="$OUTDIR/record.data"
    echo ">>> recording (call-graph=$CALLGRAPH, freq=${FREQ}Hz) -> $data" >&2
    if [[ "$CALLGRAPH" == "lbr" ]]; then
        perf record -F "$FREQ" -g lbr -o "$data" "${RUN[@]}" "${RENDER[@]}"
    else
        perf record -F "$FREQ" --call-graph dwarf,16384 -o "$data" \
            "${RUN[@]}" "${RENDER[@]}"
    fi
    echo "recorded. Inspect with:"
    echo "  perf report -i $data"
    echo "  perf annotate -i $data --symbol='<name>'"
}

# --------------------------------------------------------------------------
# Dispatch
# --------------------------------------------------------------------------
echo "lux2 perf harness"
echo "  analysis : $ANALYSIS"
echo "  scene    : $SCENE"
echo "  binary   : $LUX2_BIN"
echo "  threads  : $THREADS   duration: ${DURATION:-<full scene>}   freq: ${FREQ}Hz"
echo "  outdir   : $OUTDIR"

case "$ANALYSIS" in
    mae)       run_mae ;;
    threading) run_threading ;;
    lock)      run_lock ;;
    record)    run_record ;;
    all)       run_mae; run_threading; run_lock ;;
esac

echo
echo "Done. Reports in: $OUTDIR"
ls -1 "$OUTDIR"
