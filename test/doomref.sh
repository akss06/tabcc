#!/bin/bash
# doomref.sh <linuxdoom-1.10 dir> <doom1.wad> <work dir>
# Build DOOM with tabcc and with GCC, play demos 1-3 in both, compare every frame.
# The GCC copy gets one extra slot in sprnames[]: the original table has no
# terminator and crashes when nothing zero happens to follow it.
set -e
R=$(cd $(dirname $0)/..; pwd); L=$(realpath $1); WAD=$(realpath $2); mkdir -p $3; W=$(realpath $3); cd $W
python3 -I - $WAD doom1.wad <<'PY'
import struct, sys                      # the shareware demos say 1.9; this source is 1.10
b = bytearray(open(sys.argv[1], 'rb').read()); n, o = struct.unpack_from('<ii', b, 4)
for i in range(n):
    p, l, name = struct.unpack_from('<ii8s', b, o + 16 * i)
    if name.startswith(b'DEMO'): b[p] = 110
open(sys.argv[2], 'wb').write(b)
PY
gcc -O2 -w -o tabcc $R/src/*.c
./tabcc -w -DNORMALUNIX -DLINUX -I$L -I$R/libc/include -o doom.wasm $(ls $L/*.c | grep -v /i_) $R/doom/i_web.c $R/libc/*.c
mkdir -p ref o; cp $L/*.[ch] ref/; sed -i 's/sprnames\[NUMSPRITES\]/sprnames[NUMSPRITES+1]/' ref/info.[ch]
cd o; ls $W/ref/*.c $R/doom/i_web.c | grep -v /ref/i_ | xargs -P4 -n8 gcc -m32 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -malign-double \
  -msse2 -mfpmath=sse -O2 -w -fcommon -fno-strict-aliasing -fwrapv -std=gnu99 -DNORMALUNIX -DLINUX -Dmain=doom_main -I$W/ref -c
gcc -m32 -w -c $R/doom/native.c; gcc -m32 -o ../doomn *.o -lm; cd ..
export STEP=1
for d in 1 2 3; do (
  ./doomn -playdemo demo$d 2>&1 | grep ^frame > n$d.log || true
  node $R/test/doom.js doom.wasm doom1.wad -playdemo demo$d 2>&1 | grep ^frame > w$d.log || true
  echo "demo$d: $(wc -l < n$d.log) GCC frames, $(wc -l < w$d.log) tabcc frames, differing: $(diff n$d.log w$d.log | grep '^<' | cut -d' ' -f3 | tr '\n' ' ')"
) & done; wait
