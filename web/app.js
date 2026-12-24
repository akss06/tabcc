'use strict';
{
const T = self.tabcc, $ = id => document.getElementById(id);
const el = (tag, props, ...kids) => { const e = Object.assign(document.createElement(tag), props); e.append(...kids); return e; };
const num = n => n.toLocaleString('en-US'), kb = n => num(Math.round(n / 1024)) + ' KB';

// ------------------------------------------------------------ messages
function log(text, cls) {
  const l = $('log');
  l.append(el('div', { className: cls || '', textContent: text }));
  while (l.childNodes.length > 300) l.firstChild.remove();
  l.scrollTop = l.scrollHeight;
  return l.lastChild;
}

// ------------------------------------------------------------ workers
class Job {
  constructor(onout) {
    this.w = new Worker('worker.js'); this.n = 0; this.wait = new Map(); this.onout = onout;
    this.w.onmessage = e => {
      if ('out' in e.data) { this.onout && this.onout(e.data.out); return; }
      const p = this.wait.get(e.data.id);
      this.wait.delete(e.data.id);
      if (e.data.error) p.no(new Error(e.data.error)); else p.yes(e.data.result);
    };
    this.w.onerror = e => { for (const p of this.wait.values()) p.no(new Error(e.message)); this.wait.clear(); };
  }
  call(cmd, args) { return new Promise((yes, no) => { this.wait.set(++this.n, { yes, no }); this.w.postMessage({ id: this.n, cmd, ...args }); }); }
}
const cc = new Job();

// ------------------------------------------------------------ files
const orig = new Map(), text = new Map();   // path -> source as shipped, and as edited
let edits = {};
try { edits = JSON.parse(localStorage.getItem('tabcc-edits') || '{}'); } catch {}
function setText(path, s) {
  text.set(path, s);
  if (s === orig.get(path)) delete edits[path]; else edits[path] = s;
  try { localStorage.setItem('tabcc-edits', JSON.stringify(edits)); } catch {}
}
async function get(url, label) {
  const r = await fetch(url);
  if (!r.ok) throw new Error('could not load ' + url);
  const rd = r.body.getReader(), parts = [];
  let n = 0;
  for (;;) {
    const { done, value } = await rd.read();
    if (done) break;
    parts.push(value); n += value.length;
    if (label) $('hint').textContent = $('term').dataset.wait = label + ', ' + kb(n);
    if (label && !$('term').hidden) $('term').textContent = label + ', ' + kb(n);
  }
  const b = new Uint8Array(n);
  let o = 0;
  for (const p of parts) { b.set(p, o); o += p.length; }
  return b;
}
const loaded = {};
function bundle(name, label) {
  return loaded[name] ||= (async () => {
    const list = JSON.parse(T.dec.decode(await get(`src/${name}.json`, label)));
    for (const [p, s] of list) { orig.set(p, s); text.set(p, edits[p] ?? s); }
    await cc.call('files', { list: list.map(([p]) => [p, text.get(p)]) });
  })();
}

// ------------------------------------------------------------ programs
const ls = (dir, ext) => [...orig.keys()].filter(p => p.startsWith(dir) && p.endsWith(ext) && !p.slice(dir.length).includes('/'));
const LIBC = () => ls('libc/', '.c'), INC = ['-w', '-stats', '-Ilibc/include'];
const programs = {
  doom: { name: 'DOOM', open: 'doom/p_pspr.c', files: () => [...ls('doom/', '.c'), ...ls('doom/', '.h')], go: 'Compile and swap',
    load: () => bundle('doom', 'Loading DOOM source'),
    args: () => [...INC, '-DNORMALUNIX', '-DLINUX', '-Idoom', ...ls('doom/', '.c'), ...LIBC()] },
  lua: { name: 'Lua', open: 'demos/demo.lua', files: () => ['demos/demo.lua', ...ls('lua/', '.c'), ...ls('lua/', '.h')], go: 'Compile and run',
    load: () => bundle('lua', 'Loading Lua source'), run: () => ['lua', 'demos/demo.lua'],
    args: () => [...INC, '-Dluai_jmpbuf=int', '-DLUAI_THROW(L,c)=__throw()',
      '-DLUAI_TRY(L,c,a)=if(__try_call((void(*)(void*,void*))f,L,ud)){if(!(c)->status)(c)->status=-1;}', ...ls('lua/', '.c'), ...LIBC()] },
  sql: { name: 'SQLite', open: 'demos/demo.sql', files: () => ['demos/demo.sql', 'demos/sql.c'], go: 'Compile and run',
    load: () => loaded.sqlite ||= (async () => {
      const h = await get('src/sqlite3.h.txt'), c = await get('src/sqlite3.c.txt', 'Loading SQLite, 271,150 lines');
      await cc.call('files', { list: [['sqlite/sqlite3.h', h], ['sqlite/sqlite3.c', c]] });
    })(), run: () => ['sql'], stdin: 'demos/demo.sql',
    args: () => [...INC, '-Isqlite', '-DSQLITE_OS_OTHER=1', '-DSQLITE_THREADSAFE=0', '-DSQLITE_OMIT_LOAD_EXTENSION', '-DSQLITE_TEMP_STORE=3', '-DSQLITE_OMIT_WAL',
      '-DSQLITE_ENABLE_FTS5', '-DSQLITE_ENABLE_MATH_FUNCTIONS', '-DSQLITE_OMIT_DEPRECATED', 'sqlite/sqlite3.c', 'demos/sql.c', ...LIBC()] },
  self: { name: 'Itself', open: 'src/gen.c', files: () => [...ls('src/', '.c'), 'src/tabcc.h', ...LIBC()], go: 'Compile the compiler', self: true,
    args: () => ['-w', '-stats', '-Ilibc/include', ...['lex', 'pp', 'parse', 'gen', 'link', 'main'].map(f => `src/${f}.c`), ...LIBC()] },
  hello: { name: 'Your own', open: 'demos/hello.c', files: () => ['demos/hello.c'], go: 'Compile and run', run: () => ['hello'],
    args: () => [...INC.slice(1), 'demos/hello.c', ...LIBC()] },
};
let cur = 'doom', busy = false;

// ------------------------------------------------------------ editor
const ta = $('ta'), hl = $('hl');
let path = '';
const KW = 'auto|break|case|char|const|continue|default|do|double|else|enum|extern|float|for|goto|if|inline|int|long|register|return|short|signed|sizeof|static|struct|switch|typedef|union|unsigned|void|volatile|while|local|function|end|then|and|or|not|in|nil|true|false|select|from|where|create|table|insert|into|values|with|as|order|by|limit|group';
const LEX = new RegExp(String.raw`\/\*[\s\S]*?(?:\*\/|$)|\/\/.*|"(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*'?|^[ \t]*#.*|\b(?:${KW})\b|\b\d[\w.]*`, 'gm');
function paint() {
  const s = ta.value, lh = parseFloat(getComputedStyle($('ed')).lineHeight);
  const first = Math.max(0, Math.floor(ta.scrollTop / lh) - 2), count = Math.ceil(ta.clientHeight / lh) + 4;
  let a = 0;
  for (let i = 0; i < first; i++) { const k = s.indexOf('\n', a); if (k < 0) break; a = k + 1; }
  let b = a;
  for (let i = 0; i < count; i++) { const k = s.indexOf('\n', b); if (k < 0) { b = s.length; break; } b = k + 1; }
  hl.textContent = '';
  let at = a, m;
  LEX.lastIndex = 0;
  while ((m = LEX.exec(s)) && m.index < b) {
    const from = Math.max(m.index, a), to = Math.min(LEX.lastIndex, b);
    if (to <= from) continue;
    if (from > at) hl.append(s.slice(at, from));
    const c = m[0][0], w = m[0].trimStart()[0];
    hl.append(el('span', { className: c === '/' ? 'c' : c === '"' || c === "'" ? 's' : w === '#' ? 'p' : c >= '0' && c <= '9' ? 'n' : 'k', textContent: s.slice(from, to) }));
    at = to;
  }
  if (at < b) hl.append(s.slice(at, b));
  hl.style.transform = `translate(${-ta.scrollLeft}px,${first * lh - ta.scrollTop}px)`;
}
let painting = 0;
const repaint = () => { painting ||= requestAnimationFrame(() => { painting = 0; paint(); }); };
function where() {
  const s = ta.value.slice(0, ta.selectionStart), line = s.split('\n').length;
  $('pos').textContent = `${line}:${s.length - s.lastIndexOf('\n')}${path in edits ? '  edited' : ''}`;
}
function openFile(p, line) {
  if (!text.has(p)) return;
  path = p;
  if (![...$('file').options].some(o => o.value === p)) $('file').append(el('option', { value: p, textContent: p }));
  $('file').value = p;
  $('etitle').textContent = p.split('/').pop();
  ta.value = text.get(p);
  let o = 0;
  for (let i = 1; i < (line || 1); i++) o = ta.value.indexOf('\n', o) + 1;
  ta.setSelectionRange(o, o);
  const lh = parseFloat(getComputedStyle($('ed')).lineHeight);
  ta.scrollLeft = 0;
  ta.scrollTop = line ? (line - 5) * lh : 0;
  where();
  repaint();
}
ta.addEventListener('scroll', repaint);
ta.addEventListener('input', () => { setText(path, ta.value); where(); repaint(); showMods(); });
document.addEventListener('selectionchange', () => { if (document.activeElement === ta) where(); });
ta.addEventListener('keydown', e => {
  if (e.key === 'Tab' && !e.shiftKey) { e.preventDefault(); ta.setRangeText('\t', ta.selectionStart, ta.selectionEnd, 'end'); ta.dispatchEvent(new Event('input')); }
});
addEventListener('keydown', e => { if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) { e.preventDefault(); e.stopPropagation(); build(); } }, true);
$('file').addEventListener('change', () => openFile($('file').value));
new ResizeObserver(repaint).observe($('ed'));

// ------------------------------------------------------------ mods: edits to DOOM's source
const mods = [
  { name: 'Pistol fires rockets', file: 'doom/p_pspr.c', find: 'S_StartSound (player->mo, sfx_pistol);\n\n    P_SetMobjState',
    put: 'S_StartSound (player->mo, sfx_pistol);\n    P_SpawnPlayerMissile (player->mo, MT_ROCKET);\n\n    P_SetMobjState' },
  { name: 'Run twice as fast', file: 'doom/p_user.c', find: 'cmd->forwardmove*2048', put: 'cmd->forwardmove*4096' },
  { name: 'Imps throw three', file: 'doom/p_enemy.c', find: '    P_SpawnMissile (actor, actor->target, MT_TROOPSHOT);',
    put: `    for (damage = -1; damage <= 1; damage++)
    {
	mobj_t*	th = P_SpawnMissile (actor, actor->target, MT_TROOPSHOT);
	th->angle += damage * (ANG45/3);
	th->momx = FixedMul (th->info->speed, finecosine[th->angle>>ANGLETOFINESHIFT]);
	th->momy = FixedMul (th->info->speed, finesine[th->angle>>ANGLETOFINESHIFT]);
    }` },
  { name: 'One-punch kills', file: 'doom/p_pspr.c', find: 'damage = (P_Random ()%10+1)<<1;', put: 'damage = 1000;' },
  { name: 'Monsters ignore you', file: 'doom/p_enemy.c', find: "actor->threshold = 0;\t// any shot will wake up", put: "return;\tactor->threshold = 0;\t// any shot will wake up" },
  { name: 'Psychedelic walls', file: 'doom/r_draw.c', find: '\t*dest = dc_colormap[dc_source[(frac>>FRACBITS)&127]];',
    put: '\t*dest = 168 + ((dc_source[(frac>>FRACBITS)&127] + gametic) & 31);' },
];
function showMods() {
  $('mods').hidden = cur !== 'doom';
  if (cur !== 'doom') return;
  for (const m of mods) {
    const s = text.get(m.file) || '', on = s.includes(m.put);
    m.btn.setAttribute('aria-pressed', on);
    m.btn.disabled = !on && !s.includes(m.find);
  }
}
for (const m of mods) {
  m.btn = el('button', { type: 'button', textContent: m.name, title: 'Edits ' + m.file, onclick: () => {
    if (busy) return;
    const s = text.get(m.file), on = s.includes(m.put);
    const next = on ? s.replace(m.put, () => m.find) : s.replace(m.find, () => m.put);
    setText(m.file, next);
    openFile(m.file, next.slice(0, next.indexOf(on ? m.find : m.put)).split('\n').length);
    showMods();
    build().then(() => { if (game && !game.dead && cur === 'doom') cv.focus({ preventScroll: true }); });
  } });
  $('mods').append(m.btn);
}

// ------------------------------------------------------------ DOOM
const cv = $('cv'), g = cv.getContext('2d', { alpha: false }), img = g.createImageData(320, 200), px = new Uint32Array(img.data.buffer);
class Ready extends Error {}
let game = null, wad = null;

function startDoom(module, args) {
  const fs = new T.FS([['doom1.wad', wad]]);
  const st = game = { queue: [], dead: false, module, layout: T.layout(module) };
  const h = st.host = T.makeHost({ fs, args: ['doom', ...args], out: (fd, b) => { const t = T.dec.decode(b).trim(); if (fd === 2 && !t.startsWith('S_Init')) log(t, 'e'); }, env: h => ({
    js_present(s, p) { const m = h.u8(); st.queue.push([m.slice(s, s + 64000), m.slice(p, p + 768)]); },
    js_ready() { throw new Ready('main loop'); },
  }) });
  const inst = new WebAssembly.Instance(module, h.imports);
  h.attach(inst);
  st.image = h.u8().slice(st.layout.data, st.layout.end);
  guard(() => h.exports._start());
}
function guard(f) {
  try { return f(); }
  catch (e) {
    if (e instanceof Ready) return;
    game.dead = true;
    if (e instanceof T.Exit) { $('hint').hidden = false; $('hint').textContent = 'DOOM has exited. Press New game.'; return; }
    log('DOOM stopped: ' + e.message, 'e');
    log(String(e.stack).split('\n').filter(l => l.includes('wasm')).slice(0, 6).map(l => '  in ' + (l.trim().replace(/^at /, '').split(/[ @]/)[0])).join('\n'), 'e');
    $('hint').hidden = false; $('hint').textContent = 'DOOM crashed. Fix the source and compile again.';
  }
}
// Put new code under the running game: same memory, new functions. Static data
// whose initial value the edit changed is updated; everything else is kept.
function swapDoom(module) {
  const lay = T.layout(module), old = game;
  if (!old || old.dead || lay.hash !== old.layout.hash) return false;
  const h = old.host, mem = h.memory, sp = h.sp.value;
  const inst = new WebAssembly.Instance(module, h.imports), nm = inst.exports.memory;
  const image = new Uint8Array(nm.buffer).slice(lay.data, lay.end);
  const grow = (mem.buffer.byteLength - nm.buffer.byteLength) >> 16;
  if (grow > 0) nm.grow(grow);
  const to = new Uint8Array(nm.buffer);
  to.set(new Uint8Array(mem.buffer));
  const ro = lay.ro - lay.data;
  for (let i = 0; i < ro; i++) if (image[i] !== old.image[i]) to[lay.data + i] = image[i];
  to.set(image.subarray(ro), lay.ro);
  h.attach(inst);
  h.sp.value = sp;
  old.layout = lay; old.image = image; old.module = module;
  return true;
}
function show([s, p]) {
  const pal = new Uint32Array(256);
  for (let i = 0; i < 256; i++) pal[i] = 0xff000000 | p[i * 3 + 2] << 16 | p[i * 3 + 1] << 8 | p[i * 3];
  for (let i = 0; i < 64000; i++) px[i] = pal[s[i]];
  g.putImageData(img, 0, 0);
}
let last = 0, owed = 0;
function tick(t) {
  requestAnimationFrame(tick);
  const dt = Math.min(t - last, 100);
  last = t;
  if (cur !== 'doom' || !game) { owed = 0; return; }
  owed += dt * 35 / 1000;
  while (owed >= 1) {
    owed--;
    if (!game.queue.length && !game.dead) guard(() => game.host.exports.doom_frame());
    if (!game.queue.length) break;
    const f = game.queue.shift();      // a screen melt makes many frames at once
    if (owed < 1) show(f);
    sound();
  }
}

let ac = null, gain = null, nextAt = 0, carry = 0, muted = false;
function wake() {
  if (!ac) { try { ac = new AudioContext(); gain = ac.createGain(); gain.gain.value = muted ? 0 : .8; gain.connect(ac.destination); } catch { return; } }
  if (ac.state === 'suspended') ac.resume().catch(() => {});
}
function sound() {
  if (!ac || ac.state !== 'running' || game.dead) return;
  carry += ac.sampleRate / 35;
  const n = carry | 0;
  carry -= n;
  const p = guard(() => game.host.exports.doom_audio(n, ac.sampleRate));
  if (!p) return;
  const f = new Float32Array(game.host.memory.buffer, p, n * 2), b = ac.createBuffer(2, n, ac.sampleRate), l = b.getChannelData(0), r = b.getChannelData(1);
  for (let i = 0; i < n; i++) { l[i] = f[i * 2]; r[i] = f[i * 2 + 1]; }
  if (nextAt < ac.currentTime + .01) nextAt = ac.currentTime + .07;
  if (nextAt > ac.currentTime + .3) return;
  const s = ac.createBufferSource();
  s.buffer = b; s.connect(gain); s.start(nextAt);
  nextAt += n / ac.sampleRate;
}

const keymap = { ArrowRight: 0xae, ArrowLeft: 0xac, ArrowUp: 0xad, ArrowDown: 0xaf, Escape: 27, Enter: 13, NumpadEnter: 13, Tab: 9, Backspace: 127,
  ShiftLeft: 0xb6, ShiftRight: 0xb6, ControlLeft: 0x9d, ControlRight: 0x9d, AltLeft: 0xb8, AltRight: 0xb8, Space: 32, Minus: 45, Equal: 61,
  KeyW: 0xad, KeyS: 0xaf, KeyA: 44, KeyD: 46, KeyE: 32, KeyF: 0x9d };
for (let i = 1; i <= 12; i++) keymap['F' + i] = 0x80 + (i < 11 ? 0x3a + i : 0x4c + i);
let typed = '';
function key(down, k) { if (game && !game.dead) guard(() => game.host.exports.doom_key(down, k)); }
function onKey(e, down) {
  if (e.ctrlKey && e.code === 'Enter') return;
  e.preventDefault();
  wake();
  if (e.repeat) return;
  let k = keymap[e.code];
  if (k === undefined && e.key.length === 1) k = e.key.toLowerCase().charCodeAt(0);
  if (k) key(down ? 1 : 0, k);
  if (down && e.key.length === 1) {    // cheats still work, though WASD is remapped
    typed = (typed + e.key.toLowerCase()).slice(-8);
    for (const c of ['iddqd', 'idfa', 'idkfa', 'idspispopd', 'iddt']) if (typed.endsWith(c)) { typed = ''; for (const x of c) { key(1, x.charCodeAt(0)); key(0, x.charCodeAt(0)); } }
  }
}
cv.addEventListener('keydown', e => onKey(e, true));
cv.addEventListener('keyup', e => onKey(e, false));
const held = () => { for (const k of new Set(Object.values(keymap))) key(0, k); };
cv.addEventListener('blur', () => { held(); if (game && !game.dead) { $('hint').hidden = false; $('hint').textContent = 'Click the screen to play'; } });
cv.addEventListener('focus', () => { wake(); if (game && !game.dead) $('hint').hidden = true; });
cv.addEventListener('pointerdown', () => { cv.focus(); wake(); });
for (const [label, k] of [['Left', 0xac], ['Up', 0xad], ['Down', 0xaf], ['Right', 0xae], ['Fire', 0x9d], ['Open', 32], ['Menu', 27], ['Enter', 13]]) {
  const b = el('button', { type: 'button', textContent: label });
  b.addEventListener('pointerdown', e => { e.preventDefault(); b.setPointerCapture(e.pointerId); wake(); key(1, k); });
  for (const ev of ['pointerup', 'pointercancel']) b.addEventListener(ev, () => key(0, k));
  $('pad').append(b);
}
$('pad').style.gridTemplateColumns = 'repeat(4,1fr)';
async function newGame() { if (!game) return; wake(); $('hint').hidden = true; startDoom(game.module, ['-skill', '3', '-warp', '1', '1']); cv.focus(); }

// ------------------------------------------------------------ build and run
let runner = null;
function stop() { if (runner) { runner.w.terminate(); runner = null; $('term').append('\n[stopped]\n'); buttons(); } }
function errors(s) {                   // make "file:line:" clickable
  const lines = s.trimEnd().split('\n');
  for (const l of lines) {
    const m = /^([\w./-]+):(\d+): (error|warning): (.*)/.exec(l);
    if (!m) { log(l, 'e'); continue; }
    const d = log('', 'e');
    d.append(el('button', { type: 'button', textContent: `${m[1]}:${m[2]}`, onclick: () => { openFile(m[1], +m[2]); ta.focus(); } }), ` ${m[3]}: ${m[4]}`);
    if (m[3] === 'error') openFile(m[1], +m[2]);
  }
}
// The host does not serve .wad files to everyone, so let people open their own copy.
function askWad() {
  if (game || $('wadfile')) return;
  const f = el('input', { type: 'file', id: 'wadfile', accept: '.wad' });
  f.onchange = async () => {
    const b = new Uint8Array(await f.files[0].arrayBuffer());
    if (T.dec.decode(b.slice(0, 4)) !== 'IWAD') { log(f.files[0].name + ' is not a DOOM game file (IWAD).', 'e'); return; }
    wad = patchDemos(b);
    $('hint').textContent = 'Compiling DOOM';
    build();
  };
  $('hint').replaceChildren('DOOM\'s levels and art could not be loaded here. To play, open a copy of the shareware doom1.wad. ', f);
  log('Level data is missing, so DOOM cannot start. The other programs work without it.', 'e');
}
async function build() {
  if (busy) return;
  const id = cur, p = programs[id], term = $('term');
  busy = true;
  buttons();
  try {
    if (p.load) await p.load();
    if (id === 'doom' && !wad) {
      try { wad = patchDemos(await get('doom1.wad', 'Loading level data')); }
      catch { askWad(); return; }
    }
    if (cur !== id) return;
    if (id === 'doom' && !game) $('hint').textContent = 'Compiling DOOM';
    if (id !== 'doom') { stop(); term.textContent = p.self ? '' : 'Compiling ' + p.name + '\n'; }
    await cc.call('files', { list: p.files().map(f => [f, text.get(f)]) });
    if (p.self) { await selfhost(p, term); return; }
    const r = await cc.call('compile', { args: p.args() });
    if (!r.ok) { errors(r.log); if (id !== 'doom') term.textContent = 'Not compiled. See the messages.'; else if (!game) $('hint').textContent = 'DOOM did not compile. See the messages.'; return; }
    const warn = r.log.split('\n').filter(l => /warning:/.test(l));
    if (warn.length) errors(warn.join('\n'));
    const m = /(\d+) files, (\d+) lines/.exec(r.log);
    log(`Compiled and linked ${p.name}: ${num(+m[1])} files, ${num(+m[2])} lines, ${kb(r.wasm.length)} of WebAssembly in ${Math.round(r.ms)} ms`, 'g');
    if (cur !== id) return;
    if (id === 'doom') {
      const at = game && !game.dead ? guard(() => game.host.exports.doom_where()) || 0 : 0;
      if (game && swapDoom(r.module)) log('Swapped into the running game.', 'd');
      else {
        if (game && !game.dead) log('That edit moved data around, so the game restarted' + (at ? ' at the same level.' : '.'), 'd');
        const first = !game;
        $('hint').textContent = 'Click the screen to play';
        startDoom(r.module, at ? ['-skill', String(at / 100 | 0), '-warp', '1', String(at % 100)] : []);
        if (!first) $('hint').hidden = document.activeElement === cv;
      }
    } else await runProgram(p, r.module, term);
  } catch (e) { log(String(e.message || e), 'e'); }
  finally { busy = false; buttons(); }
}
async function runProgram(p, module, term) {
  term.textContent = '';
  const me = runner = new Job(s => { if (term.textContent.length < 400000) term.append(s); });
  busy = false;
  buttons();
  try {
    await me.call('files', { list: p.files().map(f => [f, text.get(f)]) });
    const r = await me.call('run', { module, args: p.run(), stdin: p.stdin ? text.get(p.stdin) : '' });
    log(`${p.name} finished with exit code ${r.code} in ${Math.round(r.ms)} ms`, 'd');
  } catch (e) { term.append('\n' + e.message.split('\n')[0]); log(e.message.split('\n').slice(0, 6).join('\n'), 'e'); }
  me.w.terminate();
  if (runner === me) runner = null;
}
let install = null;
async function selfhost(p, term) {
  term.textContent = 'Compiling the compiler with the compiler this page is running...\n';
  const r = await cc.call('selfhost', { args: p.args() });
  if (!r.ok) { errors(r.log); term.append('Not compiled. See the messages.'); return; }
  term.append(r.log.split('\n').slice(0, 4).join('\n') + '\n\n');
  term.append(`1. This page's compiler built generation A   ${Math.round(r.ms)} ms, ${num(r.size)} bytes\n2. Generation A built generation B            ${Math.round(r.ms2)} ms\n\n`);
  term.append(r.fixed ? 'A and B are the same, byte for byte.\n' : 'A and B differ.\n');
  term.append(r.same ? 'They are also the same bytes as the compiler this page is running.\n' : 'They differ from the compiler this page is running: you changed its source.\n');
  term.append(`\nSHA-256 ${r.hash}\n`);
  log(r.fixed ? 'The compiler reproduced itself exactly.' : 'The two generations differ.', r.fixed ? 'g' : 'e');
  install = r.same ? null : r.a;
  if (install) term.append('\nPress "Use this build" to compile everything else with your version.\n');
}

// The WAD's demos say version 1.9 and this source is 1.10, which plays them
// the same but refuses the number. Relabel them in memory.
function patchDemos(b) {
  const v = new DataView(b.buffer), n = v.getInt32(4, true), dir = v.getInt32(8, true);
  for (let i = 0; i < n; i++) {
    const at = dir + i * 16;
    if (T.dec.decode(b.subarray(at + 8, at + 12)) === 'DEMO') b[v.getInt32(at, true)] = 110;
  }
  return b;
}

// ------------------------------------------------------------ chrome
function buttons() {
  const p = programs[cur], bar = $('pbar'), add = (t, f, dis) => bar.append(el('button', { type: 'button', textContent: t, onclick: f, disabled: !!dis }));
  $('go').textContent = busy ? 'Compiling' : p.go;
  $('go').disabled = busy;
  bar.textContent = '';
  if (cur === 'doom') {
    add('New game', newGame, !game);
    add(muted ? 'Sound on' : 'Sound off', () => { muted = !muted; wake(); if (gain) gain.gain.value = muted ? 0 : .8; buttons(); });
    add('Full screen', () => { const f = $('screen').requestFullscreen; if (f) f.call($('screen')).then(() => cv.focus()).catch(() => log('This viewer does not allow full screen.', 'e')); });
  } else {
    add('Stop', stop, !runner);
    if (p.self && install) add('Use this build', async () => { await cc.call('compiler', { bytes: install }); install = null; log('Now compiling with your build of the compiler.', 'g'); buttons(); }, busy);
  }
}
function select(id) {
  if (cur !== id) held();
  cur = id;
  const p = programs[id];
  document.body.className = id;
  for (const b of $('nav').children) b.setAttribute('aria-pressed', b.dataset.id === id);
  $('ptitle').textContent = p.name;
  $('screen').hidden = id !== 'doom'; $('term').hidden = id === 'doom';
  showMods(); buttons();
  const ready = p.load ? p.load() : Promise.resolve();
  ready.then(() => {
    if (cur !== id) return;
    $('file').replaceChildren(...p.files().map(f => el('option', { value: f, textContent: f })));
    openFile(p.open);
    showMods();
    if (id !== 'doom' || !game) { const go = () => { if (cur !== id) return; if (busy) setTimeout(go, 100); else build(); }; go(); }
  }).catch(e => log(e.message, 'e'));
}
for (const [id, p] of Object.entries(programs)) {
  const b = el('button', { type: 'button', onclick: () => select(id) }, el('b', { textContent: p.name[0] }), p.name.slice(1));
  b.dataset.id = id;
  $('nav').append(b);
}
$('go').addEventListener('click', build);
$('revert').addEventListener('click', () => {
  if (busy) return;
  for (const f of programs[cur].files()) if (f in edits) setText(f, orig.get(f));
  openFile(path);
  showMods();
  build();
});

(async () => {
  try {
    const bytes = await get('tabcc.wasm', 'Loading the compiler');
    await cc.call('compiler', { bytes });
    log(`Loaded the compiler: ${kb(bytes.length)}, built by itself.`);
    await bundle('tabcc');
    select('doom');
    requestAnimationFrame(tick);
  } catch (e) { $('hint').textContent = 'Could not start: ' + e.message; log(e.message, 'e'); }
})();
}
