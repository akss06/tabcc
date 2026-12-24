# Gather sources into web/src/*.json: arrays of [path, text], one per line.
import json, glob, os, sys, shutil
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
dl = sys.argv[1]
def rd(p): return open(p, encoding='latin-1').read()
def out(name, items):
    with open(f'{root}/web/src/{name}.json', 'w') as f:
        f.write('[\n' + ',\n'.join(json.dumps(i, ensure_ascii=False) for i in items) + '\n]\n')
base = []
for d in ('src/*.[ch]', 'libc/*.c', 'libc/include/**/*.h', 'demos/*'):
    for p in sorted(glob.glob(f'{root}/{d}', recursive=True)): base.append([os.path.relpath(p, root), open(p).read()])
out('tabcc', base)
L = f'{dl}/doom/linuxdoom-1.10'
doom = [['doom/' + os.path.basename(p), rd(p)] for p in sorted(glob.glob(L + '/*.[ch]')) if not (os.path.basename(p).startswith('i_') and p.endswith('.c'))]
out('doom', doom + [['doom/i_web.c', open(f'{root}/doom/i_web.c').read()]])
out('lua', [['lua/' + os.path.basename(p), rd(p)] for p in sorted(glob.glob(f'{dl}/lua/l*.[ch]')) if 'ltests' not in p])
Q = f'{dl}/sqlite/package/deps/sqlite3'
shutil.copy(f'{Q}/sqlite3.c', f'{root}/web/src/sqlite3.c.txt'); shutil.copy(f'{Q}/sqlite3.h', f'{root}/web/src/sqlite3.h.txt')
