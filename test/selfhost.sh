#!/bin/bash
# Bootstrap: GCC builds stage 0; each stage compiles the next. Stages 1, 2 and
# 3 must be the same bytes.
set -e
R=$(cd $(dirname $0)/..; pwd); W=${1:-$(mktemp -d)}; cd $R
SRC="src/lex.c src/pp.c src/parse.c src/gen.c src/link.c src/main.c libc/malloc.c libc/start.c libc/stdio.c libc/stdlib.c libc/string.c"
gcc -O2 -w -o $W/stage0 src/*.c
$W/stage0 -Ilibc/include -o $W/stage1.wasm $SRC
node test/run.js $W/stage1.wasm -stats -Ilibc/include -o $W/stage2.wasm $SRC
node test/run.js $W/stage2.wasm -Ilibc/include -o $W/stage3.wasm $SRC
sha256sum $W/stage[123].wasm; ls -l $W/stage3.wasm
cmp $W/stage1.wasm $W/stage2.wasm && cmp $W/stage2.wasm $W/stage3.wasm && echo "fixed point reached"
