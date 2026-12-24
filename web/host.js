// The host side of the C library: an in-memory file system and the imports
// that libc/*.c declares but does not define. Shared by the page and by Node.
'use strict';
(function (root) {
const enc = new TextEncoder(), dec = new TextDecoder();

class Exit extends Error { constructor(code) { super('exit ' + code); this.code = code; } }
class Throw extends Error {}

class FS {
  constructor(files) { this.files = new Map(files || []); }
  write(path, data) { this.files.set(norm(path), typeof data === 'string' ? enc.encode(data) : data); }
  read(path) { return this.files.get(norm(path)); }
  text(path) { const d = this.read(path); return d && dec.decode(d); }
}
function norm(p) {
  const out = [];
  for (const s of p.split('/')) { if (s === '..') out.pop(); else if (s && s !== '.') out.push(s); }
  return out.join('/');
}

// opts: fs, args, stdin (Uint8Array), out(fd, bytes), env (extra imports)
function makeHost(opts) {
  const fs = opts.fs, fds = [null, null, null];
  const h = { memory: null, table: null, sp: null, exports: null, exitCode: null };
  const u8 = () => new Uint8Array(h.memory.buffer);
  h.str = p => { const m = u8(); let e = p; while (m[e]) e++; return dec.decode(m.slice(p, e)); };
  h.u8 = u8;
  let inPos = 0;
  const env = {
    __host_open(path, flags) {
      const name = norm(h.str(path));
      let data = fs.files.get(name);
      if (!data && !(flags & 64)) return -1;
      if (!data || (flags & 512)) { data = new Uint8Array(0); fs.files.set(name, data); }
      const f = { name, data, len: data.length, pos: 0, app: !!(flags & 1024), dirty: false };
      let fd = 3;
      while (fds[fd]) fd++;
      fds[fd] = f;
      return fd;
    },
    __host_close(fd) {
      const f = fds[fd];
      if (!f) return -1;
      sync(f);
      fds[fd] = null;
      return 0;
    },
    __host_read(fd, p, n) {
      if (fd === 0) {
        const src = opts.stdin || new Uint8Array(0), k = Math.min(n, src.length - inPos);
        u8().set(src.subarray(inPos, inPos + k), p);
        inPos += k;
        return k;
      }
      const f = fds[fd];
      if (!f) return -1;
      const k = Math.max(0, Math.min(n, f.len - f.pos));
      u8().set(f.data.subarray(f.pos, f.pos + k), p);
      f.pos += k;
      return k;
    },
    __host_write(fd, p, n) {
      if (fd === 1 || fd === 2) { opts.out(fd, u8().slice(p, p + n)); return n; }
      const f = fds[fd];
      if (!f) return -1;
      if (f.app) f.pos = f.len;
      const end = f.pos + n;
      if (!f.dirty || end > f.data.length) {   // copy on first write, then double
        const d = new Uint8Array(Math.max(end, f.dirty ? f.data.length * 2 : f.len, 256));
        d.set(f.data.subarray(0, f.len));
        f.data = d;
        f.dirty = true;
      }
      f.data.set(u8().subarray(p, p + n), f.pos);
      f.pos = end;
      if (end > f.len) f.len = end;
      return n;
    },
    __host_seek(fd, off, whence) {
      const f = fds[fd];
      if (!f) return -1;
      const to = off + (whence === 1 ? f.pos : whence === 2 ? f.len : 0);
      if (to < 0) return -1;
      return f.pos = to;
    },
    __host_unlink(p) { return fs.files.delete(norm(h.str(p))) ? 0 : -1; },
    __host_rename(a, b) {
      const from = norm(h.str(a)), d = fs.files.get(from);
      if (!d) return -1;
      fs.files.delete(from);
      fs.files.set(norm(h.str(b)), d);
      return 0;
    },
    __host_exit(code) { throw new Exit(code); },
    __host_argc() { return opts.args.length; },
    __host_arg(i, p, cap) { const b = enc.encode(opts.args[i]); if (cap) u8().set(b.subarray(0, cap), p); return b.length; },
    __host_now() { return Date.now(); },
    __host_clock() { return performance.now(); },
    __try_call(f, a, b) {
      const sp = h.sp.value;
      try { h.table.get(f)(a, b, 0, 0, 0, 0, 0, 0); return 0; }
      catch (e) {
        if (!(e instanceof Throw) && !(e instanceof RangeError)) throw e;
        h.sp.value = sp;
        return e instanceof Throw ? 1 : 2;
      }
    },
    __throw() { throw new Throw('uncaught __throw'); },
    fmod: (a, b) => a % b, exp2: x => 2 ** x,
  };
  for (const f of ['sin', 'cos', 'tan', 'asin', 'acos', 'atan', 'atan2', 'sinh', 'cosh', 'tanh', 'asinh', 'acosh', 'atanh',
    'exp', 'log', 'log2', 'log10', 'log1p', 'expm1', 'pow', 'cbrt', 'hypot']) env[f] = Math[f];
  function sync(f) { if (f.dirty) { fs.files.set(f.name, f.data.slice(0, f.len)); } }
  h.syncAll = () => { for (const f of fds) if (f) sync(f); };
  Object.assign(env, opts.env ? opts.env(h) : {});
  h.imports = { env };
  h.attach = instance => { const e = h.exports = instance.exports; h.memory = e.memory; h.table = e.table; h.sp = e.sp; };
  return h;
}

// Run a program to completion. Returns its exit code.
function run(module, opts) {
  const h = makeHost(opts);
  h.attach(new WebAssembly.Instance(module, h.imports));
  try { h.exports._start(); }
  catch (e) { if (!(e instanceof Exit)) { h.syncAll(); throw e; } h.exitCode = e.code; }
  h.syncAll();
  return h.exitCode;
}

// The hot-swap record that the linker leaves in a custom section.
function layout(module) {
  const s = WebAssembly.Module.customSections(module, 'tabcc')[0];
  if (!s) return null;
  const v = new DataView(s);
  const i = k => v.getInt32(k * 4, true);
  return { hash: i(0), data: i(1), bss: i(2), ro: i(3), end: i(4), heap: i(5) };
}

const api = { FS, makeHost, run, layout, Exit, norm, enc, dec };
if (typeof module !== 'undefined' && module.exports) module.exports = api; else root.tabcc = api;
})(typeof self !== 'undefined' ? self : globalThis);
