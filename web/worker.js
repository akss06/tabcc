// Runs the compiler, and finished programs, off the main thread.
importScripts('host.js');
'use strict';
const T = self.tabcc, files = new T.FS();
let compiler = null, compilerBytes = null;

function compile(mod, args) {
  let log = '';
  const t0 = performance.now();
  files.files.delete('out.wasm');
  const code = T.run(mod, { fs: files, args: ['tabcc', ...args, '-o', 'out.wasm'], out: (fd, b) => { log += T.dec.decode(b); } });
  const wasm = code === 0 ? files.read('out.wasm') : null;
  return { ok: !!wasm, log, wasm, ms: performance.now() - t0 };
}
const same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
const hex = async b => [...new Uint8Array(await crypto.subtle.digest('SHA-256', b))].map(x => x.toString(16).padStart(2, '0')).join('');

const cmds = {
  files({ list }) { for (const [p, d] of list) files.write(p, d); return {}; },
  compiler({ bytes }) { compiler = new WebAssembly.Module(bytes); compilerBytes = bytes; return {}; },
  compile({ args }) {
    const r = compile(compiler, args);
    if (r.ok) r.module = new WebAssembly.Module(r.wasm);
    return r;
  },
  async selfhost({ args }) {
    const a = compile(compiler, args);
    if (!a.ok) return a;
    const b = compile(new WebAssembly.Module(a.wasm), args);
    return { ok: b.ok, log: a.log + b.log, a: a.wasm, ms: a.ms, ms2: b.ms, size: a.wasm.length,
      fixed: b.ok && same(a.wasm, b.wasm), same: same(a.wasm, compilerBytes), hash: await hex(a.wasm) };
  },
  run({ module, args, stdin }) {
    const t0 = performance.now();
    const code = T.run(module, { fs: files, args, stdin: T.enc.encode(stdin || ''), out: (fd, b) => postMessage({ out: T.dec.decode(b), fd }) });
    return { code, ms: performance.now() - t0 };
  },
};
onmessage = async e => {
  const { id, cmd, ...rest } = e.data;
  try { postMessage({ id, result: await cmds[cmd](rest) }); }
  catch (err) { postMessage({ id, error: String(err && err.stack || err) }); }
};
