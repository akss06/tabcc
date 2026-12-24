// node run.js prog.wasm [args...]: run a program against the real file system.
const fs = require('fs'), T = require('../web/host.js');
const [, , file, ...args] = process.argv;
class DiskFS extends T.FS {
  constructor() { super(); const real = this.files, disk = {
    get: n => { if (real.has(n)) return real.get(n); for (const p of [n, '/' + n]) try { if (fs.statSync(p).isFile()) return new Uint8Array(fs.readFileSync(p)); } catch {} },
    set: (n, d) => { real.set(n, d); if (d.length) { try { fs.writeFileSync('/' + n, d); } catch { fs.writeFileSync(n, d); } } },
    delete: n => real.delete(n) }; this.files = disk; }
}
let stdin; try { if (!process.stdin.isTTY) stdin = new Uint8Array(fs.readFileSync(0)); } catch {}
const m = new WebAssembly.Module(fs.readFileSync(file));
process.exitCode = T.run(m, { fs: new DiskFS(), args: [file, ...args], stdin, out: (fd, b) => fs.writeSync(fd, b) });
