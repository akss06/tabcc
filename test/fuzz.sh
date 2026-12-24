#!/bin/bash
# Differential fuzzing: fuzz.sh <first seed> <count>. Compares checksums of
# random csmith programs with GCC in 32-bit mode.
export R=$(cd $(dirname $0)/..; pwd) W=$(mktemp -d) CC=${CC:-/tmp/tabcc}
one() {
  s=$1
  csmith --seed $s --no-packed-struct --max-funcs 6 --max-block-depth 4 > $W/$s.c
  gcc -m32 -malign-double -msse2 -mfpmath=sse -O1 -w -I/usr/include/csmith -o $W/$s.gcc $W/$s.c 2>/dev/null || { echo "gccfail $s"; return; }
  timeout 1 $W/$s.gcc > $W/$s.exp 2>&1 || { echo "timeout $s"; rm -f $W/$s.*; return; }
  $CC -w -I$R/libc/include -I/usr/include/csmith -o $W/$s.wasm $W/$s.c $R/libc/*.c >$W/$s.err 2>&1 || { echo "NOCOMPILE $s $(head -1 $W/$s.err)"; return; }
  timeout 30 node $R/test/run.js $W/$s.wasm </dev/null >$W/$s.out 2>&1
  if cmp -s $W/$s.exp $W/$s.out; then echo "ok $s"; rm -f $W/$s.*; else echo "DIFF $s $W/$s.c $(head -c 200 $W/$s.out | tr '\n' ' ')"; fi
}
export -f one
seq $1 $(($1 + $2 - 1)) | xargs -P4 -I{} bash -c 'one {}' > $W/log
grep -vE '^(ok|timeout)' $W/log | head -20
echo "$(grep -c ^ok $W/log) match, $(grep -c ^timeout $W/log) skipped (GCC build ran over 1 s), of $2"
