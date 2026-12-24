// node doom.js doom.wasm doom1.wad [doom args]: print frame hashes, like native.c
const fs = require('fs'), T = require('../web/host.js');
const [, , file, wad, ...args] = process.argv;
let h = 2166136261, n = 0; class Ready extends Error {}
const vfs = new T.FS(); vfs.write('doom1.wad', new Uint8Array(fs.readFileSync(wad)));
const host = T.makeHost({ fs: vfs, args: ['doom', ...args], out: (fd, b) => fs.writeSync(fd, b), env: h_ => ({
  js_present(s, p) { const m = h_.u8();
    for (let i = 0; i < 64000; i++) h = Math.imul(h ^ m[s + i], 16777619); for (let i = 0; i < 768; i++) h = Math.imul(h ^ m[p + i], 16777619);
    if (++n === +process.env.DUMP) fs.writeFileSync('wasm.raw', m.slice(s, s + 64000));
    if (n % (process.env.STEP || 100) === 0) console.log(`frame ${n} ${(h >>> 0).toString(16).padStart(8, '0')}`);
    if (process.env.STEP === '1') h = 2166136261; },
  js_ready() { throw new Ready(); } }) });
host.attach(new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(file)), host.imports));
try { host.exports._start(); } catch (e) { if (!(e instanceof Ready)) throw e; }
try { for (;;) host.exports.doom_frame(); } catch (e) { if (!(e instanceof T.Exit)) throw e; }
