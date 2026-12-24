#!/bin/bash
# Run the c-testsuite: cts.sh <c-testsuite dir> [tabcc binary]
export D=$1/tests/single-exec CC=${2:-/tmp/tabcc} R=$(cd $(dirname $0)/..; pwd) W=$(mktemp -d)
one() {
  n=$1
  if ! $CC -w -I$R/libc/include -o $W/$n.wasm $D/$n.c $R/libc/*.c >$W/$n.err 2>&1; then echo "NOCOMPILE $n $(head -1 $W/$n.err)"; return; fi
  timeout 20 node $R/test/run.js $W/$n.wasm </dev/null >$W/$n.out 2>&1; rc=$?
  if [ $rc = 0 ] && cmp -s $W/$n.out $D/$n.c.expected; then echo "ok $n"; else echo "FAIL $n rc=$rc $(head -c 150 $W/$n.out | head -2 | tr '\n' ' ')"; fi
}
export -f one
ls $D/*.c | xargs -n1 basename -s .c | xargs -P4 -I{} bash -c 'one {}' | sort > $W/log
grep -v ^ok $W/log; echo "$(grep -c ^ok $W/log) of $(wc -l < $W/log) pass"
