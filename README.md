# tabcc

A C99 compiler, linker and C library, written from scratch in C, that emits
WebAssembly directly. It compiles itself, and it runs in a browser tab, where it
builds DOOM from source and swaps edited code into the running game.

**Try it: https://akss06.github.io/tabcc/**

Claude Code built this from one open-ended prompt ("cook up something insane"),
in about 39 minutes. That covers the choice of project, the code, the page and
the tests. DOOM, Lua and SQLite are their authors' own work.

    src/    the compiler: lex, preprocess, parse, generate, link (~4,800 lines)
    libc/   the C library and its headers
    doom/   i_web.c, DOOM's platform layer; native.c, a headless GCC reference
    demos/  small programs the page offers
    web/    the page; host.js is the "operating system" that modules import
    test/   the checks below

## Use

    gcc -O2 -o tabcc src/*.c
    ./tabcc -Ilibc/include -o hello.wasm demos/hello.c libc/*.c
    node test/run.js hello.wasm

`tabcc [-o out.wasm] [-I dir] [-D name[=v]] [-U name] [-stack=bytes] [-stats] [-w] files.c`

To serve the page, point any static server at `web/`, for example
`python3 -m http.server -d web`. `web/pack.py <downloads>`
regenerates the source bundles in `web/src` after a change to `src`, `libc` or
`doom`; copy `stage3.wasm` from `test/selfhost.sh <dir>` to `web/tabcc.wasm`
after a change to the compiler.

## How it works

1. The preprocessor feeds a one-pass parser. Expressions become typed trees;
   statements go straight into basic blocks, so `goto`, `switch` and loops are
   all just edges.
2. WebAssembly has no `goto`. Structured blocks and loops are rebuilt from the
   dominator tree (Ramsey, "Beyond Relooper"). Irreducible graphs get a
   dispatcher block.
3. The linker drops what `_start` and the exports can't reach, resolves
   addresses, and writes adapters where a call and a definition disagree on the
   signature, which 1993 C does freely.
4. For a hot swap, the new module takes over the old one's memory. Static data
   is merged three ways, so a changed initializer applies and live state stays.
   If variables moved, the game restarts at the same level.

## Checks

| Check | Result |
| --- | --- |
| `test/selfhost.sh` | stages 1, 2 and 3 are the same bytes |
| `test/cts.sh` (c-testsuite) | 214 of 220 pass |
| `test/fuzz.sh` (csmith against `gcc -m32`) | 1,777 checksums match, no mismatch; 223 seeds not compared, nearly all because the program exceeded the time limit |
| `test/doomref.sh` (DOOM demos 1-3 against GCC) | 11,104 of 11,107 frames identical |

The three differing frames are off by a few pixels. In two of them, two GCC
builds with different heap layouts also disagree, because the game reads past
the end of a texture. The third (demo 2, frame 2546) looks the same but was not
reproduced between GCC builds.

## Not supported

Variable-length arrays, GNU statement expressions, `push_macro`, `wchar.h`,
`setjmp` and threads. `_Generic` mishandles `const`. There is no optimizer to
speak of; the browser's engine does that work.

## License

tabcc is under the MIT license (`LICENSE`). That does not cover the third-party
files below, which keep their own terms. A DOOM build made with tabcc contains
id Software's code, so the GPL v2 applies to it.

### Third-party material

Notices are in `licenses/`.

- `web/src/doom.json`: id Software's DOOM source, GPL v2. `doom/i_web.c` is the
  only file added to it.
- `web/doom1.wad`: the DOOM shareware episode, unmodified, copyright id Software.
- `web/src/lua.json`: Lua 5.4.7, MIT.
- `web/src/sqlite3.*.txt`: SQLite 3.54.1, public domain.
