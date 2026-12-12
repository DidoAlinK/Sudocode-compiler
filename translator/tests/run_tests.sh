#!/usr/bin/env bash
# Usage: tests/run_tests.sh [path/to/algo2c]
#  ok/*.algo   translate, compile the C with gcc, run it (stdin from .in) and compare stdout with .out
#  err/*.algo  must fail with exit code 1 and the first stderr line must equal the .err file
set -u
cd "$(dirname "$0")"
BIN="${1:-../algo2c}"
case "$BIN" in /*) ;; *) BIN="../$BIN" ;; esac

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
pass=0
fail=0

ok()  { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1: $2"; }

for f in ok/*.algo; do
  name=${f%.algo}
  if ! "$BIN" "$f" > "$tmp/out.c" 2> "$tmp/err.txt"; then
    bad "$name" "translation failed: $(head -n1 "$tmp/err.txt")"; continue
  fi
  if ! gcc -std=c99 -Wall -Wextra -Werror -Wno-unused-variable -Wno-unused-but-set-variable \
       -o "$tmp/prog" "$tmp/out.c" 2> "$tmp/cc.txt"; then
    bad "$name" "generated C does not compile: $(head -n1 "$tmp/cc.txt")"; continue
  fi
  input=/dev/null
  [ -f "$name.in" ] && input="$name.in"
  "$tmp/prog" < "$input" > "$tmp/actual.txt"
  if diff -q "$name.out" "$tmp/actual.txt" > /dev/null; then
    ok "$name"
  else
    bad "$name" "output differs"; diff "$name.out" "$tmp/actual.txt" | head -n 6
  fi
done

for f in err/*.algo; do
  name=${f%.algo}
  "$BIN" "$f" > "$tmp/out.c" 2> "$tmp/err.txt"
  status=$?
  actual=$(head -n1 "$tmp/err.txt")
  expected=$(cat "$name.err")
  if [ "$status" -eq 1 ] && [ "$actual" = "$expected" ] && [ ! -s "$tmp/out.c" ]; then
    ok "$name"
  else
    bad "$name" "status=$status, got '$actual', expected '$expected'"
  fi
done

# Robustness: hostile inputs must be rejected with exit code 1 (never crash, never hang)
rep() { local out="" i; for ((i = 0; i < $2; i++)); do out+="$1"; done; printf '%s' "$out"; }
HEAD=$'Algo H\nVariables:\nx : integer\nb : boolean\nBegin\n'

limit_case() {   # name, program text, expected substring of the first error ("" = must succeed)
  local name=$1 text=$2 want=$3
  printf '%s' "$text" > "$tmp/limit.algo"
  "$BIN" "$tmp/limit.algo" > "$tmp/out.c" 2> "$tmp/err.txt"
  local status=$?
  if [ -z "$want" ]; then
    if [ "$status" -eq 0 ]; then ok "limits/$name"; else bad "limits/$name" "expected success, status=$status"; fi
  elif [ "$status" -eq 1 ] && head -n1 "$tmp/err.txt" | grep -q "$want"; then
    ok "limits/$name"
  else
    bad "limits/$name" "status=$status, first line: $(head -n1 "$tmp/err.txt")"
  fi
}

limit_case parens-300   "${HEAD}x <- $(rep '(' 300)1$(rep ')' 300)"                   "nesting too deep"
limit_case parens-100   "${HEAD}x <- $(rep '(' 100)1$(rep ')' 100)"                   ""
limit_case chain-1500   "${HEAD}x <- $(rep 'x+' 1500)x"                               "expression too complex"
limit_case chain-500    "${HEAD}x <- $(rep 'x+' 500)x"                                ""
limit_case ifs-300      "${HEAD}$(rep $'If (b) Then\n' 300)"$'\n'"x <- 1"$'\n'"$(rep $'End If\n' 300)" "nesting too deep"
limit_case ifs-50       "${HEAD}$(rep $'If (b) Then\n' 50)"$'\n'"x <- 1"$'\n'"$(rep $'End If\n' 50)"    ""
limit_case arrays-17    $'Algo H\nVariables:\na : '"$(rep 'array of 2 ' 17)"$'integer\nBegin\n' "too many dimensions"
limit_case arrays-16    $'Algo H\nVariables:\na : '"$(rep 'array of 2 ' 16)"$'integer\nBegin\n' ""

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
