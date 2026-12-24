// The linker: dead code removal, layout, call adapters, and the module itself.
#include "tabcc.h"

Glob *globs, **globs_tail = &globs;
Sig *sigs; int nsigs; static int csigs;

Glob *new_glob(Ident *id, const char *name) {
  Glob *g = alloc(sizeof(Glob));
  g->id = id; g->name = (char *)name; g->sig = -1; g->align = 1;
  *globs_tail = g;
  globs_tail = &g->next;
  return g;
}

void add_reloc(Glob *g, int off, int kind, Glob *target, int add, int sig) {
  g->rel = grow(g->rel, &g->crel, g->nrel + 1, sizeof(Reloc));
  Reloc *r = &g->rel[g->nrel++];
  r->off = off; r->kind = kind; r->g = target; r->add = add; r->sig = sig;
}

int sig_intern(u8 *p, int np, int ret) {
  for (int i = 0; i < nsigs; i++)
    if (sigs[i].np == np && sigs[i].ret == ret && (!np || !memcmp(sigs[i].s, p, np))) return i;
  sigs = grow(sigs, &csigs, nsigs + 1, sizeof(Sig));
  sigs[nsigs].s = (u8 *)save((char *)p, np);
  sigs[nsigs].np = np; sigs[nsigs].ret = ret;
  return nsigs++;
}

#define WIDE 8
int canon_sig(int s) {            // the signature a function has in the table
  static u8 all[WIDE] = {0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F};
  Sig *g = &sigs[s];
  if (g->np > WIDE || (g->ret && g->ret != 0x7F)) return s;
  for (int i = 0; i < g->np; i++) if (g->s[i] != 0x7F) return s;
  return sig_intern(all, WIDE, 0x7F);
}

typedef struct Adapter { struct Adapter *next; Glob *g; int sig, index; } Adapter;
static Adapter *ahash[1024];
static Glob **work; static int nwork, cwork;
static Glob **table; static int ntable, ctable;
static int nadapters;

static void mark(Glob *g) {
  if (g->live) return;
  g->live = 1;
  work = grow(work, &cwork, nwork + 1, sizeof(Glob *));
  work[nwork++] = g;
}

static int resolve(Glob *g, int sig) {  // index of a function callable with sig
  if (g->sig == sig) return g->index;
  int h = (g->index * 31 + sig) & 1023;
  Adapter *a = ahash[h];
  while (a && (a->g != g || a->sig != sig)) a = a->next;
  if (a) return a->index;
  fatal("internal: no adapter for %s", g->name);
  return 0;
}
typedef struct { Glob *g; int sig; } Need;
static Need *needs; static int nneeds, cneeds;
static void want(Glob *g, int sig) {
  if (g->sig == sig) return;
  needs = grow(needs, &cneeds, nneeds + 1, sizeof(Need));
  needs[nneeds].g = g; needs[nneeds++].sig = sig;
}

static void convert(Buf *b, int from, int to) {
  if (from == to) return;
  if (!to) { b_byte(b, 0x1A); return; }
  if (!from) {
    static u8 z[8];
    if (to == 0x7F) { b_byte(b, 0x41); b_byte(b, 0); }
    else if (to == 0x7E) { b_byte(b, 0x42); b_byte(b, 0); }
    else if (to == 0x7D) { b_byte(b, 0x43); b_bytes(b, z, 4); }
    else { b_byte(b, 0x44); b_bytes(b, z, 8); }
    return;
  }
  static u8 ops[4][4] = {  // [from][to], in the order f64 f32 i64 i32
    {0, 0xB6, 0xB0, 0xAA}, {0xBB, 0, 0xAE, 0xA8}, {0xB9, 0xB4, 0, 0xA7}, {0xB7, 0xB2, 0xAC, 0}
  };
  int o = ops[from - 0x7C][to - 0x7C];
  if (to >= 0x7E && from <= 0x7D) { b_byte(b, 0xFC); b_u32(b, (from == 0x7D ? 0 : 2) + (to == 0x7E ? 4 : 0)); return; }
  b_byte(b, o);
}

static void section(Buf *out, int id, Buf *s) {
  b_byte(out, id);
  b_u32(out, s->n);
  b_bytes(out, s->p, s->n);
  s->n = 0;
}

static int align_up(int n, int a) { return (n + a - 1) & -a; }
static void put32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static u32 hash_bytes(u32 h, const void *p, int n) {
  const u8 *b = p;
  while (n--) h = (h ^ *b++) * 16777619u;
  return h;
}

int stat_live, stat_code, stat_data;

void link_output(Buf *out, int stack_size) {
  Glob *g, *heap = NULL;
  Ident *id = intern0("__heap_base");
  if (id->glob) { heap = id->glob; heap->defined = 1; }

  id = intern0("_start");
  if (id->glob && id->glob->defined) id->glob->exported = 1;
  for (g = globs; g; g = g->next) if (g->exported && g->defined) mark(g);
  if (!nwork) fatal("nothing to link: no _start and no exported functions");

  // Reach everything, recording which functions need an address.
  table = grow(table, &ctable, 1, sizeof(Glob *));
  table[ntable++] = NULL;
  for (int i = 0; i < nwork; i++) {
    g = work[i];
    for (int k = 0; k < g->nrel; k++) {
      Reloc *r = &g->rel[k];
      if (!r->g) continue;
      mark(r->g);
      if (r->kind == R_ADDR && r->g->is_func && !r->g->slot) {
        r->g->slot = ntable;
        table = grow(table, &ctable, ntable + 1, sizeof(Glob *));
        table[ntable++] = r->g;
      }
    }
  }

  // Undefined functions become imports, typed by their declaration.
  int nimports = 0, nfuncs = 0;
  for (g = globs; g; g = g->next) {
    if (!g->live || g->defined) continue;
    if (!g->is_func) error_at(g->tok, "undefined variable '%s'", g->name);
    if (g->ty->oldstyle) {        // no prototype anywhere: use a call's types
      for (int i = 0; i < nwork && g->sig < 0; i++)
        for (int k = 0; k < work[i]->nrel; k++)
          if (work[i]->rel[k].g == g && work[i]->rel[k].kind == R_CALL) { g->sig = work[i]->rel[k].sig; break; }
    }
    if (g->sig < 0) g->sig = func_sig(g->ty);
    g->index = nimports++;
  }
  for (g = globs; g; g = g->next) if (g->live && g->defined && g->is_func) { g->index = nimports + nfuncs++; }

  // Adapters: one per (function, signature) that a call site needs.
  for (int i = 0; i < nwork; i++)
    for (int k = 0; k < work[i]->nrel; k++) {
      Reloc *r = &work[i]->rel[k];
      if (r->kind == R_CALL && r->sig != r->g->sig) want(r->g, r->sig);
    }
  for (int i = 1; i < ntable; i++) want(table[i], canon_sig(table[i]->sig));
  for (int i = 0; i < nneeds; i++) {
    int h = (needs[i].g->index * 31 + needs[i].sig) & 1023;
    Adapter *a = ahash[h];
    while (a && (a->g != needs[i].g || a->sig != needs[i].sig)) a = a->next;
    if (a) continue;
    a = alloc(sizeof(Adapter));
    a->g = needs[i].g; a->sig = needs[i].sig;
    a->next = ahash[h]; ahash[h] = a;
    a->index = nimports + nfuncs + nadapters++;
  }
  Adapter **list = alloc((nadapters + 1) * sizeof(Adapter *));
  for (int h = 0; h < 1024; h++) for (Adapter *a = ahash[h]; a; a = a->next) list[a->index - nimports - nfuncs] = a;

  // Memory: a guard page's worth of nothing, stack, data, bss, constants, heap.
  // The stack is at the bottom so that overflowing it traps.
  int addr = 1024 + align_up(stack_size, 16), stack_top = addr;
  u32 layout = 2166136261u;
  int data_start = addr, ro_start = 0, bss_start = 0;
  for (int pass = 0; pass < 3; pass++) {
    if (pass == 1) bss_start = addr;
    if (pass == 2) ro_start = addr;
    for (g = globs; g; g = g->next) {
      if (!g->live || g->is_func || g == heap || !g->defined) continue;
      if ((g->rodata ? 2 : g->data ? 0 : 1) != pass) continue;
      addr = align_up(addr, g->align);
      g->addr = addr;
      addr += g->size;
      if (pass < 2) { layout = hash_bytes(layout, &g->size, 4); layout = hash_bytes(layout, g->name, strlen(g->name)); }
    }
  }
  for (int i = 1; i < ntable; i++) layout = hash_bytes(layout, table[i]->name, strlen(table[i]->name));
  int data_end = addr;
  // Leave room so that small edits do not move the heap.
  int heap_base = align_up(addr + 4096, 65536);
  if (heap) heap->addr = heap_base;
  layout = hash_bytes(layout, &heap_base, 4);

  Buf s = {0, 0, 0};
  b_bytes(out, "\0asm\1\0\0\0", 8);

  b_u32(&s, nsigs);
  for (int i = 0; i < nsigs; i++) {
    b_byte(&s, 0x60);
    b_u32(&s, sigs[i].np);
    b_bytes(&s, sigs[i].s, sigs[i].np);
    b_u32(&s, sigs[i].ret != 0);
    if (sigs[i].ret) b_byte(&s, sigs[i].ret);
  }
  section(out, 1, &s);

  if (nimports) {
    b_u32(&s, nimports);
    for (g = globs; g; g = g->next) if (g->live && !g->defined) {
      b_str(&s, "env", 3);
      b_str(&s, g->name, strlen(g->name));
      b_byte(&s, 0);
      b_u32(&s, g->sig);
    }
    section(out, 2, &s);
  }

  b_u32(&s, nfuncs + nadapters);
  for (g = globs; g; g = g->next) if (g->live && g->defined && g->is_func) b_u32(&s, g->sig);
  for (int i = 0; i < nadapters; i++) b_u32(&s, list[i]->sig);
  section(out, 3, &s);

  b_u32(&s, 1); b_byte(&s, 0x70); b_byte(&s, 1); b_u32(&s, ntable); b_u32(&s, ntable);
  section(out, 4, &s);
  b_u32(&s, 1); b_byte(&s, 0); b_u32(&s, heap_base >> 16);
  section(out, 5, &s);
  b_u32(&s, 1); b_byte(&s, 0x7F); b_byte(&s, 1); b_byte(&s, 0x41); b_i64(&s, stack_top); b_byte(&s, 0x0B);
  section(out, 6, &s);

  int nex = 3;
  for (g = globs; g; g = g->next) if (g->live && g->exported && g->is_func) nex++;
  b_u32(&s, nex);
  b_str(&s, "memory", 6); b_byte(&s, 2); b_u32(&s, 0);
  b_str(&s, "table", 5); b_byte(&s, 1); b_u32(&s, 0);
  b_str(&s, "sp", 2); b_byte(&s, 3); b_u32(&s, 0);
  for (g = globs; g; g = g->next) if (g->live && g->exported && g->is_func) {
    b_str(&s, g->name, strlen(g->name)); b_byte(&s, 0); b_u32(&s, g->index);
  }
  section(out, 7, &s);

  if (ntable > 1) {
    b_u32(&s, 1); b_byte(&s, 0); b_byte(&s, 0x41); b_i64(&s, 1); b_byte(&s, 0x0B);
    b_u32(&s, ntable - 1);
    for (int i = 1; i < ntable; i++) b_u32(&s, resolve(table[i], canon_sig(table[i]->sig)));
    section(out, 9, &s);
  }

  Buf f = {0, 0, 0};
  b_u32(&s, nfuncs + nadapters);
  for (g = globs; g; g = g->next) {
    if (!g->live || !g->defined || !g->is_func) continue;
    f.n = 0;
    b_bytes(&f, g->locals.p, g->locals.n);
    int pos = 0;
    for (int k = 0; k < g->nrel; k++) {
      Reloc *r = &g->rel[k];
      b_bytes(&f, g->code.p + pos, r->off - pos);
      pos = r->off;
      switch (r->kind) {
      case R_CALL: b_byte(&f, 0x10); b_u32(&f, resolve(r->g, r->sig)); break;
      case R_ADDR: b_byte(&f, 0x41); b_i64(&f, (int)((r->g->is_func ? r->g->slot : r->g->addr) + r->add)); break;
      case R_EPILOGUE: if (g->frame) { b_byte(&f, 0x20); b_u32(&f, g->align); b_byte(&f, 0x24); b_byte(&f, 0); } break;
      }
    }
    b_bytes(&f, g->code.p + pos, g->code.n - pos);
    b_byte(&f, 0x0B);
    b_u32(&s, f.n);
    b_bytes(&s, f.p, f.n);
  }
  for (int i = 0; i < nadapters; i++) {
    Sig *from = &sigs[list[i]->sig], *to = &sigs[list[i]->g->sig];
    f.n = 0;
    b_u32(&f, 0);
    for (int k = 0; k < to->np; k++) {
      if (k < from->np) { b_byte(&f, 0x20); b_u32(&f, k); convert(&f, from->s[k], to->s[k]); }
      else convert(&f, 0, to->s[k]);
    }
    b_byte(&f, 0x10); b_u32(&f, list[i]->g->index);
    convert(&f, to->ret, from->ret);
    b_byte(&f, 0x0B);
    b_u32(&s, f.n);
    b_bytes(&s, f.p, f.n);
  }
  stat_live = nfuncs; stat_code = s.n;
  section(out, 10, &s);

  // Data, written as one image per region and split at long runs of zeros.
  u8 *img = malloc(data_end - data_start + 16);
  if (!img) fatal("out of memory");
  memset(img, 0, data_end - data_start + 16);
  for (g = globs; g; g = g->next) {
    if (!g->live || g->is_func || !g->data) continue;
    u8 *p = img + (g->addr - data_start);
    memcpy(p, g->data, g->size);
    for (int k = 0; k < g->nrel; k++) {
      Reloc *r = &g->rel[k];
      put32(p + r->off, (r->g->is_func ? r->g->slot : r->g->addr) + r->add);
    }
  }
  int nseg = 0, end = data_end - data_start;
  f.n = 0;
  for (int i = 0; i < end;) {
    while (i < end && !img[i]) i++;
    if (i >= end) break;
    int j = i, z = 0;
    while (j < end && z < 16) z = img[j++] ? 0 : z + 1;
    int e = j - z;
    b_byte(&f, 0); b_byte(&f, 0x41); b_i64(&f, data_start + i); b_byte(&f, 0x0B);
    b_u32(&f, e - i);
    b_bytes(&f, img + i, e - i);
    nseg++;
    i = j;
  }
  stat_data = f.n;
  b_u32(&s, nseg);
  b_bytes(&s, f.p, f.n);
  section(out, 11, &s);

  // Function names, for readable stack traces.
  b_str(&s, "name", 4);
  f.n = 0;
  b_u32(&f, nimports + nfuncs + nadapters);
  for (int pass = 0; pass < 2; pass++)
    for (g = globs; g; g = g->next) if (g->live && g->is_func && g->defined == pass) { b_u32(&f, g->index); b_str(&f, g->name, strlen(g->name)); }
  for (int i = 0; i < nadapters; i++) { b_u32(&f, list[i]->index); b_str(&f, list[i]->g->name, strlen(list[i]->g->name)); }
  b_byte(&s, 1); b_u32(&s, f.n); b_bytes(&s, f.p, f.n);
  section(out, 0, &s);

  // What a host needs to swap this module into a running program.
  b_str(&s, "tabcc", 5);
  int info[6] = {(int)layout, data_start, bss_start, ro_start, data_end, heap_base};
  for (int i = 0; i < 6; i++) { u8 w[4]; put32(w, info[i]); b_bytes(&s, w, 4); }
  section(out, 0, &s);
}
