#!/usr/bin/env bash
# Runs ctest with the given arguments while a sampler writes, once a second, what the machine is doing: its load, CPU,
# IO and memory pressure, memory left and being written back, and every process listing its tests
# (--gtest_list_tests, ctest's test discovery) with its state, CPU %, what it waits in, age and size. When ctest fails,
# the last 30 s of samples follow its output, with the kernel, the host kind, the core count, vm.mmap_rnd_bits and the
# compiler. A discovery that runs out of time then shows whether the machine was stalled (pressure or writeback high)
# or the process was stuck (the machine quiet, the process asleep). ctest's exit code is this script's.
#
# A listing shows as two processes: the shell ctest runs it through (its arguments hold --gtest_list_tests too; it
# waits in do_wait) and the test binary itself, the line that says what holds the start.
#
# Usage: ctest_with_machine_samples.sh <ctest arguments...>
#   CI's sanitize job (.github/workflows/build-suite.yml) runs its tests with it.
#   PP_MACHINE_SAMPLES: the samples file (default: a new file under ${RUNNER_TEMP:-/tmp}); it is kept.
set -uo pipefail

SHOW_SECONDS=30
# The build tree ctest runs in (--test-dir), for the compiler its tests were built with.
test_dir="."
prev=""
for arg in "$@"; do
  [[ "${prev}" == "--test-dir" ]] && test_dir="${arg}"
  prev="${arg}"
done
samples="${PP_MACHINE_SAMPLES:-$(mktemp "${RUNNER_TEMP:-/tmp}/machine-samples.XXXXXX")}"

# One sample: a line that starts it, then what was read, each line indented.
sample() {
  echo "=== $(date -u +%H:%M:%S.%3N)"
  echo "  load: $(cat /proc/loadavg)"
  local p
  for p in cpu io memory; do
    [[ -r "/proc/pressure/${p}" ]] && echo "  pressure ${p}: $(paste -sd ' ' "/proc/pressure/${p}")"
  done
  echo "  memory: $(grep -E '^(MemAvailable|Dirty|Writeback):' /proc/meminfo | tr -s ' ' | paste -sd ';' -)"
  # Each listing: pid, state, CPU %, the kernel function it waits in, seconds alive, RSS (KiB), command.
  ps -eo pid=,stat=,pcpu=,wchan:24=,etimes=,rss=,args= 2>/dev/null | grep -F -e '--gtest_list_tests' | grep -v -F 'grep' \
    | cut -c1-300 | sed 's/^/  listing: /'
}

sampler() {
  local sleeper=""
  trap '[[ -z "${sleeper}" ]] || kill "${sleeper}" 2>/dev/null; exit 0' TERM
  while :; do
    sample >> "${samples}" 2>/dev/null
    sleep 1 &
    sleeper=$!
    wait "${sleeper}"
    sleeper=""
  done
}

# Its stdout and stderr are /dev/null: nothing of it reaches ctest's output but what is shown after a failure.
sampler > /dev/null 2>&1 &
sampler_pid=$!

rc=0
ctest "$@" || rc=$?

kill -TERM "${sampler_pid}" 2>/dev/null
wait "${sampler_pid}" 2>/dev/null

if (( rc != 0 )); then
  vendor="$(cat /sys/class/dmi/id/sys_vendor 2>/dev/null || echo '?')"
  product="$(cat /sys/class/dmi/id/product_name 2>/dev/null || echo '?')"
  # Readable by root only: sudo without a prompt where it is allowed (hosted runners), else "unreadable".
  rnd_bits="$(cat /proc/sys/vm/mmap_rnd_bits 2>/dev/null || sudo -n cat /proc/sys/vm/mmap_rnd_bits 2>/dev/null \
    || echo unreadable)"
  compiler="$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "${test_dir}/CMakeCache.txt" 2>/dev/null | head -n 1)"
  # The build tree's compiler only: with no cache to name it, "?" (another compiler's version would mislead).
  compiler_line="?"
  [[ -n "${compiler}" ]] && compiler_line="${compiler} ($("${compiler}" --version 2>/dev/null | head -n 1 || echo '?'))"
  echo
  echo "Machine samples, the last ${SHOW_SECONDS} s before ctest ended (exit ${rc});" \
    "kernel $(uname -r); host ${vendor} ${product}; cores $(nproc 2>/dev/null || echo '?');" \
    "vm.mmap_rnd_bits ${rnd_bits};" \
    "compiler ${compiler_line}:"
  awk -v keep="${SHOW_SECONDS}" '
    /^=== / { n++ }
    { line[n] = line[n] $0 "\n" }
    END { for (i = (n > keep ? n - keep + 1 : 1); i <= n; i++) printf "%s", line[i] }' "${samples}"
fi
exit "${rc}"
