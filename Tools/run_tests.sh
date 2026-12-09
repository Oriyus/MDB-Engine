#!/usr/bin/env bash
# Linux / macOS version of Tools/run_tests.ps1: runs each Examples/Assets/Scripts/*_test.lua in the editor, one after
# another, and reports what passed and failed (the same rules: the run line from each script's header, <folder> = a
# fresh folder per test, the end line "<name>: N passed, M failed" or "<name>: done").
#
#   Tools/run_tests.sh [-c Debug|Release] [-f "ui_*"] [-t 150] [-e <editor>]
#
# The editor defaults to ~/mdb-build/<config>/bin/MDBEditor (Tools/build_linux.sh). Logs: ~/mdb-build/test-logs.
set -u
config=Debug; filter='*'; timeout=150; exe=""
while getopts "c:f:t:e:" o; do
    case $o in c) config=$OPTARG ;; f) filter=$OPTARG ;; t) timeout=$OPTARG ;; e) exe=$OPTARG ;; *) exit 2 ;; esac
done
root="$(cd "$(dirname "$0")/.." && pwd)"
[ -n "$exe" ] || exe="$HOME/mdb-build/$config/bin/MDBEditor"
[ -x "$exe" ] || { echo "No editor at $exe (build it first: Tools/build_linux.sh $config)"; exit 2; }
logdir="$HOME/mdb-build/test-logs"
# WSL: Mesa picks llvmpipe (software) unless told to use the GPU through Direct3D 12
if [ -e /dev/dxg ] && [ -z "${GALLIUM_DRIVER:-}" ]; then export GALLIUM_DRIVER=d3d12; fi
mkdir -p "$logdir"

shopt -s nullglob
tests=()
for f in "$root"/Examples/Assets/Scripts/*_test.lua; do
    b=$(basename "$f" .lua)
    [[ $b == $filter ]] && tests+=("$f")
done
[ ${#tests[@]} -gt 0 ] || { echo "No test scripts match '$filter'"; exit 2; }

echo "Running ${#tests[@]} test(s) with $exe"
start=$(date +%s)
bad=(); passedTests=0; checks=0
for f in "${tests[@]}"; do
    name=$(basename "$f" .lua)
    # the run line: every MDB_X=value in the header's comment lines
    vars=$(head -n 20 "$f" | grep -E '^\s*--' | grep -oE 'MDB_[A-Z0-9_]+=[^[:space:]]+' | sed -E 's/[,).]+$//')
    if ! grep -q '^MDB_TEST_SCRIPT=' <<<"$vars"; then
        printf "%-26s SKIP    (no run line in its header)\n" "$name"; continue
    fi
    saves="$logdir/$name-saves"
    rm -rf "$saves"
    log="$logdir/$name.txt"
    envs=(MDB_PROJECT=Examples MDB_WINDOWED=1 "MDB_QUIT_AFTER=$((timeout + 10))")
    while IFS= read -r kv; do
        [ -n "$kv" ] || continue
        envs+=("${kv/<folder>/$saves}")
    done <<<"$vars"
    began=$(date +%s)
    ( cd "$(dirname "$exe")" && exec env $(env | grep -oE '^MDB_[A-Z0-9_]+' | sed 's/^/-u /') "${envs[@]}" "$exe" ) >"$log" 2>"$log.err" &
    pid=$!
    endre="$name: ([0-9]+) passed, ([0-9]+) failed|$name: done"
    finished=0
    while kill -0 $pid 2>/dev/null && [ $(( $(date +%s) - began )) -lt "$timeout" ]; do
        sleep 0.3
        if grep -qE "$endre" "$log"; then finished=1; break; fi
    done
    if kill -0 $pid 2>/dev/null; then sleep 0.3; kill -9 $pid 2>/dev/null; fi
    wait $pid 2>/dev/null
    [ $finished = 1 ] || grep -qE "$endre" "$log" && finished=1
    secs=$(( $(date +%s) - began ))

    passLines=$(grep -c "$name: PASS" "$log")
    failLines=$(grep "$name: FAIL" "$log")
    errors=$(grep "\[script\].*$name\.lua" "$log")
    summary=$(grep -oE "$name: [0-9]+ passed, [0-9]+ failed" "$log" | tail -1)
    if [ -n "$summary" ]; then
        passed=$(sed -E 's/.*: ([0-9]+) passed.*/\1/' <<<"$summary"); failed=$(sed -E 's/.* ([0-9]+) failed/\1/' <<<"$summary")
    else
        passed=$passLines; failed=$(grep -c "$name: FAIL" "$log")
    fi
    note=""
    if [ $finished != 1 ]; then result=TIMEOUT; note="no end line within $timeout s"
    elif [ -n "$errors" ]; then result=FAIL; note="script error"
    elif [ "$failed" -gt 0 ] || [ -n "$failLines" ]; then result=FAIL
    elif [ "$passed" -eq 0 ]; then result=FAIL; note="no checks passed"
    else result=PASS; fi
    printf "%-26s %-7s %3s passed %3s failed %5s s  %s\n" "$name" "$result" "$passed" "$failed" "$secs" "$note"
    checks=$((checks + passed))
    if [ $result = PASS ]; then passedTests=$((passedTests + 1)); else
        bad+=("$name")
        [ -n "$failLines" ] && sed 's/^/    /' <<<"$failLines"
        [ -n "$errors" ] && sed 's/^/    /' <<<"$errors"
        echo "    log: $log"
    fi
done
echo
total=$(( $(date +%s) - start ))
if [ ${#bad[@]} -eq 0 ]; then echo "All $passedTests tests passed ($checks checks) in $total s"; exit 0; fi
echo "${#bad[@]} of ${#tests[@]} tests did not pass: ${bad[*]}"
exit 1
