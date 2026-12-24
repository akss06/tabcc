// Code generation: expression trees to stack code, and arbitrary control flow
// to WebAssembly's nested blocks ("Beyond Relooper", Ramsey 2022).
#include "tabcc.h"

int stat_funcs, stat_irreducible;

static Glob *G;                   // function being generated
static Buf *C;                    // its code
static int nlocals;
static int frame, tmp_off, tmp_max, frame_used;
static Sym *fp;                   // local holding the frame base
static Sym *sret;
static Type *fty;

enum { I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, F64 = 0x7C };

static void op(int c) { b_byte(C, c); }
static void i32c(int v) { op(0x41); b_i64(C, v); }

// ---------------------------------------------------------------- locals
static int lt_type, lt_count, lt_groups;
static void new_local_type(int vt) {
  if (lt_count && lt_type == vt) { lt_count++; return; }
  if (lt_count) { b_u32(&G->locals, lt_count); b_byte(&G->locals, lt_type); lt_groups++; }
  lt_type = vt; lt_count = 1;
}
static int slot(Sym *s) {
  if (s->slot < 0) { s->slot = nlocals++; new_local_type(valtype(s->ty)); }
  return s->slot;
}
typedef struct Tmp { struct Tmp *next; Sym *s; int vt; } Tmp;
static Tmp *free_tmps;
static Tmp *tmp_get(int vt) {
  for (Tmp **p = &free_tmps; *p; p = &(*p)->next)
    if ((*p)->vt == vt) { Tmp *t = *p; *p = t->next; return t; }
  Tmp *t = alloc(sizeof(Tmp));
  t->vt = vt;
  t->s = new_temp(ty_int);
  t->s->slot = nlocals++;
  new_local_type(vt);
  return t;
}
static void tmp_put(Tmp *t) { t->next = free_tmps; free_tmps = t; }

static void lget(int s) { op(0x20); b_u32(C, s); }
static void lset(int s) { op(0x21); b_u32(C, s); }
static void ltee(int s) { op(0x22); b_u32(C, s); }

static int in_reg(Sym *s) { return !s->addr_taken && s->ty->kind != TSTRUCT && s->ty->kind != TARRAY; }

static int frame_off(Sym *s) {
  if (s->off < 0) {
    int a = s->ty->align;
    if (s->ty->kind == TARRAY && s->ty->size >= 16 && a < 8) a = 8;
    frame = (frame + a - 1) & -a;
    s->off = frame;
    frame += s->ty->size;
  }
  frame_used = 1;
  return s->off;
}
// Call frames and struct temporaries sit after the variables. Their offsets
// are only known once every variable has a place, so they grow downwards from
// a second region addressed through its own relocation-free base local.
static Sym *tp;
static int tmp_area(int size, int align) {
  tmp_off = (tmp_off + align - 1) & -align;
  int o = tmp_off;
  tmp_off += size;
  if (tmp_off > tmp_max) tmp_max = tmp_off;
  frame_used = 1;
  return o;
}

// ---------------------------------------------------------------- expressions
static void gen(Node *n);
static void gen_void(Node *n);
static void gen_bool(Node *n);
static void gen_cast(Type *from, Type *to);

static int gen_addr(Node *a) {    // pushes a base, returns a constant offset
  if (a->op == N_ADD && a->r->op == N_NUM && a->r->ival >= 0 && a->r->ival < 1024 && a->ty->size == 4) {
    gen(a->l);
    return a->r->ival;
  }
  if (a->op == N_LADDR && a->ival >= 0) { int o = frame_off(a->sym); lget(slot(fp)); return o + a->ival; }
  gen(a);
  return 0;
}

static void mem(int o, int align, int off) { op(o); b_u32(C, align); b_u32(C, off); }

static void load(Type *t, int off) {
  switch (t->kind) {
  case TBOOL: case TUCHAR: mem(0x2D, 0, off); break;
  case TCHAR: case TSCHAR: mem(0x2C, 0, off); break;
  case TSHORT: mem(0x2E, 1, off); break;
  case TUSHORT: mem(0x2F, 1, off); break;
  case TLLONG: case TULLONG: mem(0x29, 3, off); break;
  case TFLOAT: mem(0x2A, 2, off); break;
  case TDOUBLE: case TLDOUBLE: mem(0x2B, 3, off); break;
  default: mem(0x28, 2, off);
  }
}
static void store(Type *t, int off) {
  switch (t->kind) {
  case TBOOL: case TUCHAR: case TCHAR: case TSCHAR: mem(0x3A, 0, off); break;
  case TSHORT: case TUSHORT: mem(0x3B, 1, off); break;
  case TLLONG: case TULLONG: mem(0x37, 3, off); break;
  case TFLOAT: mem(0x38, 2, off); break;
  case TDOUBLE: case TLDOUBLE: mem(0x39, 3, off); break;
  default: mem(0x36, 2, off);
  }
}

static void f64c(double d) { op(0x44); b_bytes(C, &d, 8); }

static void constant(Type *t, i64 v, double f) {
  switch (valtype(t)) {
  case I32: i32c((int)v); break;
  case I64: op(0x42); b_i64(C, v); break;
  case F32: { float x = f; op(0x43); b_bytes(C, &x, 4); break; }
  case F64: f64c(f); break;
  }
}

// opcode tables: columns i32, i64, f32, f64; unsigned variants follow signed
static int binop(int o, Type *t) {
  int v = valtype(t), u = t->uns;
  if (v == I32 || v == I64) {
    int b = v == I32 ? 0x6A : 0x7C;
    switch (o) {
    case N_ADD: return b; case N_SUB: return b + 1; case N_MUL: return b + 2;
    case N_DIV: return b + 3 + u; case N_MOD: return b + 5 + u;
    case N_AND: return b + 7; case N_OR: return b + 8; case N_XOR: return b + 9;
    case N_SHL: return b + 10; case N_SHR: return b + 11 + u;
    }
    b = v == I32 ? 0x46 : 0x51;
    switch (o) {
    case N_EQ: return b; case N_NE: return b + 1; case N_LT: return b + 2 + u;
    case N_GT: return b + 4 + u; case N_LE: return b + 6 + u; case N_GE: return b + 8 + u;
    }
  } else {
    int b = v == F32 ? 0x92 : 0xA0;
    switch (o) {
    case N_ADD: return b; case N_SUB: return b + 1; case N_MUL: return b + 2; case N_DIV: return b + 3;
    }
    b = v == F32 ? 0x5B : 0x61;
    switch (o) {
    case N_EQ: return b; case N_NE: return b + 1; case N_LT: return b + 2;
    case N_GT: return b + 3; case N_LE: return b + 4; case N_GE: return b + 5;
    }
  }
  fatal("internal: bad operator %d", o);
  return 0;
}

static void narrow(Type *t) {
  switch (t->kind) {
  case TCHAR: case TSCHAR: op(0xC0); break;
  case TSHORT: op(0xC1); break;
  case TUCHAR: i32c(255); op(0x71); break;
  case TUSHORT: i32c(65535); op(0x71); break;
  }
}

static void nonzero(Type *t) {    // value on the stack to 0 or 1
  switch (valtype(t)) {
  case I32: op(0x45); op(0x45); break;
  case I64: op(0x50); op(0x45); break;
  case F32: op(0x43); b_bytes(C, "\0\0\0\0", 4); op(0x5C); break;
  case F64: f64c(0); op(0x62); break;
  }
}

static void gen_cast(Type *from, Type *to) {
  if (to->kind == TVOID) { if (valtype(from)) op(0x1A); return; }
  if (to->kind == TBOOL) { if (from->kind != TBOOL) nonzero(from); return; }
  int a = valtype(from), b = valtype(to);
  if (a == b) {
    if (b == I32 && to->size < 4 && !(from->size < to->size && (from->uns || !to->uns)) && !(from->size == to->size && from->uns == to->uns)) narrow(to);
    return;
  }
  switch (b) {
  case I32:
    if (a == I64) { op(0xA7); narrow(to); return; }
    op(0xFC); b_u32(C, (a == F32 ? 0 : 2) + (to->uns && to->size == 4));
    narrow(to);
    return;
  case I64:
    if (a == I32) { op(from->uns ? 0xAD : 0xAC); return; }
    op(0xFC); b_u32(C, (a == F32 ? 4 : 6) + to->uns);
    return;
  case F32:
    if (a == F64) { op(0xB6); return; }
    op((a == I32 ? 0xB2 : 0xB4) + from->uns);
    return;
  case F64:
    if (a == F32) { op(0xBB); return; }
    op((a == I32 ? 0xB7 : 0xB9) + from->uns);
    return;
  }
}

static void copy_mem(int size, int align) {  // [dst src] -> []
  if (!size) { op(0x1A); op(0x1A); return; }
  if (size <= 64) {
    Tmp *d = tmp_get(I32), *s = tmp_get(I32);
    lset(s->s->slot); lset(d->s->slot);
    // Load everything first: the two may overlap exactly.
    int o = 0;
    while (o < size) {
      int k = size - o >= 8 ? 8 : size - o >= 4 ? 4 : size - o >= 2 ? 2 : 1;
      lget(d->s->slot);
      lget(s->s->slot);
      mem(k == 8 ? 0x29 : k == 4 ? 0x28 : k == 2 ? 0x2F : 0x2D, 0, o);
      mem(k == 8 ? 0x37 : k == 4 ? 0x36 : k == 2 ? 0x3B : 0x3A, 0, o);
      o += k;
    }
    tmp_put(d); tmp_put(s);
    return;
  }
  i32c(size);
  op(0xFC); b_u32(C, 10); op(0); op(0);
}

static u64 field_mask(Field *f) { return f->bitw == 64 ? ~0ull : (1ull << f->bitw) - 1; }

static void extract(Field *f) {   // unit on the stack to the field's value
  int wide = f->ty->size == 8, w = wide ? 64 : 32;
  Type *t = f->ty;
  if (!t->uns || t->kind == TCHAR) {
    if (w - f->bitw - f->bitoff) { if (wide) { op(0x42); b_i64(C, w - f->bitw - f->bitoff); op(0x86); } else { i32c(w - f->bitw - f->bitoff); op(0x74); } }
    if (w - f->bitw) { if (wide) { op(0x42); b_i64(C, w - f->bitw); op(0x87); } else { i32c(w - f->bitw); op(0x75); } }
    return;
  }
  if (f->bitoff) { if (wide) { op(0x42); b_i64(C, f->bitoff); op(0x88); } else { i32c(f->bitoff); op(0x76); } }
  if (f->bitw + f->bitoff < t->size * 8) { if (wide) { op(0x42); b_i64(C, field_mask(f)); op(0x83); } else { i32c((int)field_mask(f)); op(0x71); } }
}

static Type *unit_type(Field *f) { // unsigned type that loads the whole unit
  static Type u8t, u16t;
  if (f->ty->size == 1) { u8t = *f->ty; u8t.kind = TUCHAR; u8t.uns = 1; return &u8t; }
  if (f->ty->size == 2) { u16t = *f->ty; u16t.kind = TUSHORT; u16t.uns = 1; return &u16t; }
  return f->ty;
}

// Store the value in local v into bit-field f at address local a + off.
static void insert_bits(Field *f, int a, int off, int v) {
  int wide = f->ty->size == 8;
  u64 m = field_mask(f) << f->bitoff;
  lget(a);
  lget(a);
  load(unit_type(f), off);
  if (wide) { op(0x42); b_i64(C, (i64)~m); op(0x83); } else { i32c((int)(u32)~m); op(0x71); }
  lget(v);
  if (f->bitoff) { if (wide) { op(0x42); b_i64(C, f->bitoff); op(0x86); } else { i32c(f->bitoff); op(0x74); } }
  if (wide) { op(0x42); b_i64(C, (i64)m); op(0x83); op(0x84); } else { i32c((int)(u32)m); op(0x71); op(0x72); }
  store(unit_type(f), off);
}
// Reduce a value on the stack to what the bit-field would hold.
static void clip(Field *f) {
  Field g = *f;
  if (f->ty->kind == TBOOL) return;
  g.bitoff = 0;
  extract(&g);
}

static int simple_addr(Node *a) { // cheap and free of side effects to repeat
  if (a->op == N_LADDR || a->op == N_GADDR || a->op == N_NUM) return 1;
  if (a->op == N_LVAR) return in_reg(a->sym);
  if (a->op == N_ADD) return simple_addr(a->l) && a->r->op == N_NUM;
  return 0;
}

// Does evaluating e possibly change the register variable s?
static int writes(Node *e, Sym *s) {
  if (!e) return 0;
  if ((e->op == N_ASSIGN || e->op == N_ASGOP || e->op == N_POSTOP) && e->l->op == N_LVAR && e->l->sym == s) return 1;
  if (writes(e->l, s) || writes(e->r, s) || writes(e->c, s)) return 1;
  if (e->op == N_CALL) for (Node *a = e->r; a; a = a->next) if (writes(a, s)) return 1;
  return 0;
}
static Sym *addr_var(Node *a) { while (a->op == N_ADD) a = a->l; return a->op == N_LVAR ? a->sym : NULL; }

static Node *strip_narrow(Node *r, Type *t) {  // stores truncate by themselves
  while (r->op == N_CAST && r->ty->kind != TBOOL && t->kind != TBOOL && t->size < 4 && r->ty->size >= t->size &&
         valtype(r->ty) == I32 && valtype(r->l->ty) == I32 && r->l->op != N_BITF) r = r->l;
  return r;
}

static void gen_assign(Node *n, int want) {
  Node *l = n->l;
  Type *t = l->ty;
  if (t->kind == TSTRUCT) {
    int off;
    Tmp *d = NULL;
    // The value may be a call that writes through its own temporary.
    off = gen_addr(l->l);
    if (off) { i32c(off); op(0x6A); }
    if (want) { d = tmp_get(I32); ltee(d->s->slot); }
    gen(n->r);
    copy_mem(t->size, t->align);
    if (want) { lget(d->s->slot); tmp_put(d); }
    return;
  }
  if (l->op == N_LVAR && in_reg(l->sym)) {
    gen(n->r);
    if (want) ltee(slot(l->sym)); else lset(slot(l->sym));
    return;
  }
  if (l->op == N_BITF) {
    Tmp *a = tmp_get(I32), *v = tmp_get(valtype(t));
    int off = gen_addr(l->l);
    lset(a->s->slot);
    gen(n->r);
    lset(v->s->slot);
    insert_bits(l->f, a->s->slot, off, v->s->slot);
    if (want) { lget(v->s->slot); clip(l->f); }
    tmp_put(a); tmp_put(v);
    return;
  }
  int off;
  if (l->op == N_LVAR) { off = frame_off(l->sym); lget(slot(fp)); }
  else off = gen_addr(l->l);
  gen(want ? n->r : strip_narrow(n->r, t));
  if (want) {
    Tmp *v = tmp_get(valtype(t));
    ltee(v->s->slot);
    store(t, off);
    lget(v->s->slot);
    tmp_put(v);
  } else store(t, off);
}

static void gen_asgop(Node *n, int want) {
  Node *l = n->l;
  Type *t = l->ty, *ct = n->cty;
  int post = n->op == N_POSTOP;
  if (l->op == N_LVAR && in_reg(l->sym)) {
    int s = slot(l->sym);
    if (post && want) lget(s);
    lget(s);
    gen_cast(t, ct);
    gen(n->r);
    op(binop(n->sub, ct));
    gen_cast(ct, t);
    if (want && !post) ltee(s); else lset(s);
    return;
  }
  Tmp *a = NULL, *v = NULL;
  int off = 0, bits = l->op == N_BITF;
  Node *ad = l->op == N_LVAR ? NULL : l->l;
  int simple = !bits && (!ad || (simple_addr(ad) && !(addr_var(ad) && writes(n->r, addr_var(ad)))));
  if (simple) {
    if (ad) gen_addr(ad); else { frame_off(l->sym); lget(slot(fp)); }
    if (ad) off = gen_addr(ad); else { off = frame_off(l->sym); lget(slot(fp)); }
  } else {
    a = tmp_get(I32);
    off = gen_addr(ad);
    if (bits) lset(a->s->slot);
    else { ltee(a->s->slot); lget(a->s->slot); }
  }
  if (bits) lget(a->s->slot);
  load(bits ? unit_type(l->f) : t, off);
  if (bits) extract(l->f);
  if (want || bits) v = tmp_get(valtype(t));
  if (want && post) ltee(v->s->slot);
  gen_cast(t, ct);
  gen(n->r);
  op(binop(n->sub, ct));
  gen_cast(ct, t);
  if (bits) {
    Tmp *w = post && want ? tmp_get(valtype(t)) : v;
    lset(w->s->slot);
    insert_bits(l->f, a->s->slot, off, w->s->slot);
    if (w != v) tmp_put(w);
    if (want) { lget(v->s->slot); if (!post) clip(l->f); }
  } else {
    if (want && !post) ltee(v->s->slot);
    store(t, off);
    if (want) lget(v->s->slot);
  }
  if (a) tmp_put(a);
  if (v) tmp_put(v);
}

static void area_addr(int off) {  // address inside the temporary region
  lget(slot(tp));
  if (off) { i32c(off); op(0x6A); }
}

static void gen_call(Node *n, int want) {
  Type *ft = n->cty;
  int ret = -1, area = -1, save_off = tmp_off;
  int direct = n->l->op == N_GADDR && !n->l->ival && n->l->g->is_func;
  Tmp *fn = NULL;
  if (ft->base->kind == TSTRUCT) { ret = tmp_area(ft->base->size, 8); save_off = tmp_off; }
  int nfix = n->ival, i = 0, vsize = 0;
  Node *a;
  if (ft->variadic) {
    for (a = n->r; a; a = a->next, i++) if (i >= nfix) {
      if (a->ty->align == 8) vsize = (vsize + 7) & ~7;
      vsize += a->ty->size < 4 ? 4 : (a->ty->size + 3) & ~3;
    }
    if (vsize) area = tmp_area(vsize, 8);
  }
  if (!direct && n->l->op != N_LVAR) { fn = tmp_get(I32); gen(n->l); lset(fn->s->slot); }
  if (ret >= 0) area_addr(ret);
  vsize = i = 0;
  for (a = n->r; a; a = a->next, i++) {
    if (i < nfix) {
      if (a->ty->kind == TSTRUCT) {   // pass a private copy
        int c = tmp_area(a->ty->size, 8);
        area_addr(c);
        gen(a);
        copy_mem(a->ty->size, a->ty->align);
        area_addr(c);
      } else gen(a);
      continue;
    }
    if (a->ty->align == 8) vsize = (vsize + 7) & ~7;
    if (a->ty->kind == TSTRUCT) { area_addr(area + vsize); gen(a); copy_mem(a->ty->size, a->ty->align); }
    else { lget(slot(tp)); gen(a); store(a->ty, area + vsize); }
    vsize += a->ty->size < 4 ? 4 : (a->ty->size + 3) & ~3;
  }
  if (ft->variadic) { if (area >= 0) area_addr(area); else i32c(0); }
  if (direct) add_reloc(G, C->n, R_CALL, n->l->g, 0, n->sub);
  else {
    // Indirect calls use a widened signature, so that calling through a
    // pointer with the wrong number of arguments behaves as it does natively.
    int cs = canon_sig(n->sub);
    for (int k = sigs[n->sub].np; k < sigs[cs].np; k++) i32c(0);
    if (fn) lget(fn->s->slot); else gen(n->l);
    op(0x11); b_u32(C, cs); op(0);
    if (!sigs[n->sub].ret && sigs[cs].ret) op(0x1A);
  }
  if (fn) tmp_put(fn);
  tmp_off = save_off;
  if (ret >= 0) { if (want) area_addr(ret); }
  else if (!want && sigs[n->sub].ret) op(0x1A);
}

static void gen_builtin(Node *n) {
  if (n->l) gen(n->l);
  if (n->r) gen(n->r);
  switch (n->sub) {
  case B_ALLOCA: {
    Tmp *t = tmp_get(I32);
    frame_used = 1;               // the epilogue must restore sp
    i32c(15); op(0x6A); i32c(-16); op(0x71); lset(t->s->slot);
    op(0x23); op(0); lget(t->s->slot); op(0x6B); ltee(t->s->slot);
    op(0x24); op(0);
    lget(t->s->slot);
    tmp_put(t);
    break;
  }
  case B_SQRT: op(0x9F); break;
  case B_FLOOR: op(0x9C); break;
  case B_CEIL: op(0x9B); break;
  case B_TRUNC: op(0x9D); break;
  case B_NEAREST: op(0x9E); break;
  case B_FABS: op(0x99); break;
  case B_COPYSIGN: op(0xA6); break;
  case B_CLZ: op(0x67); break;
  case B_CTZ: op(0x68); break;
  case B_POPCNT: op(0x69); break;
  case B_CLZLL: op(0x79); op(0xA7); break;
  case B_CTZLL: op(0x7A); op(0xA7); break;
  case B_POPCNTLL: op(0x7B); op(0xA7); break;
  case B_TRAP: op(0); break;
  case B_MEMSIZE: op(0x3F); op(0); break;
  case B_MEMGROW: op(0x40); op(0); break;
  }
}

static int is_cmp(int o) { return o >= N_EQ && o <= N_GE; }

static void gen_bool(Node *n) {   // any nonzero i32 means true
  if (n->op == N_NOT) {
    Node *l = n->l;
    if (l->op == N_NOT) { gen_bool(l->l); return; }
    if (is_cmp(l->op) && valtype(l->l->ty) >= I64) {
      Node m = *l;                // integer comparisons invert exactly
      static u8 inv[] = {N_NE, N_EQ, N_GE, N_GT, N_LE, N_LT};
      m.op = inv[l->op - N_EQ];
      gen(&m);
      return;
    }
    gen(n);
    return;
  }
  if (n->op == N_NE && n->r->op == N_NUM && !n->r->ival && valtype(n->l->ty) == I32) { gen(n->l); return; }
  if (n->op == N_CAST && n->ty->kind != TBOOL && valtype(n->ty) == I32 && valtype(n->l->ty) == I32 && n->ty->size == 4) { gen_bool(n->l); return; }
  if (valtype(n->ty) == I32) { gen(n); return; }
  gen(n);
  nonzero(n->ty);
}

static void gen(Node *n) {
  Type *t = n->ty;
  switch (n->op) {
  case N_NUM: case N_FNUM: constant(t, n->ival, n->fval); return;
  case N_LVAR:
    if (in_reg(n->sym)) { lget(slot(n->sym)); return; }
    { int o = frame_off(n->sym); lget(slot(fp)); load(t, o); }
    return;
  case N_LADDR: {
    int o = frame_off(n->sym) + n->ival;
    lget(slot(fp));
    if (o) { i32c(o); op(0x6A); }
    return;
  }
  case N_GADDR: add_reloc(G, C->n, R_ADDR, n->g, n->ival, 0); return;
  case N_SADDR: gen(n->l); return;
  case N_DEREF: {
    if (t->kind == TSTRUCT || t->kind == TARRAY || t->kind == TFUNC) { gen(n->l); return; }
    int o = gen_addr(n->l);
    if (t->kind == TVOID) { op(0x1A); return; }
    load(t, o);
    return;
  }
  case N_BITF: { int o = gen_addr(n->l); load(unit_type(n->f), o); extract(n->f); return; }
  case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD: case N_AND: case N_OR:
  case N_XOR: case N_SHL: case N_SHR:
    if (n->r->op == N_NUM && t->uns && valtype(t) == I32) {
      u32 c = n->r->ival;         // unsigned division by powers of two
      if (c && !(c & (c - 1)) && (n->op == N_DIV || n->op == N_MOD)) {
        gen(n->l);
        if (n->op == N_MOD) { i32c(c - 1); op(0x71); return; }
        int k = 0;
        while (c >>= 1) k++;
        i32c(k); op(0x76);
        return;
      }
    }
    if (n->op == N_MUL && n->r->op == N_NUM && valtype(t) == I32) {
      u32 c = n->r->ival;
      if (c && !(c & (c - 1))) {
        int k = 0;
        while (c >>= 1) k++;
        gen(n->l); i32c(k); op(0x74);
        return;
      }
    }
    gen(n->l); gen(n->r);
    op(binop(n->op, t));
    return;
  case N_EQ: case N_NE: case N_LT: case N_LE: case N_GT: case N_GE:
    if (n->r->op == N_NUM && !n->r->ival && n->op == N_EQ) {
      gen(n->l);
      op(valtype(n->l->ty) == I64 ? 0x50 : 0x45);
      return;
    }
    gen(n->l); gen(n->r);
    op(binop(n->op, n->l->ty));
    return;
  case N_NEG:
    if (valtype(t) == F64) { gen(n->l); op(0x9A); return; }
    if (valtype(t) == F32) { gen(n->l); op(0x8C); return; }
    constant(t, 0, 0); gen(n->l); op(binop(N_SUB, t));
    return;
  case N_BNOT: gen(n->l); constant(t, -1, 0); op(binop(N_XOR, t)); return;
  case N_NOT:
    if (valtype(n->l->ty) == I64) { gen(n->l); op(0x50); return; }
    if (valtype(n->l->ty) == I32) { gen_bool(n->l); op(0x45); return; }
    gen(n->l); nonzero(n->l->ty); op(0x45);
    return;
  case N_ANDAND: case N_OROR:
    gen_bool(n->l);
    op(0x04); op(I32);
    if (n->op == N_ANDAND) { gen_bool(n->r); if (!is_cmp(n->r->op) && n->r->op != N_NOT && n->r->op != N_ANDAND && n->r->op != N_OROR) { op(0x45); op(0x45); } op(0x05); i32c(0); }
    else { i32c(1); op(0x05); gen_bool(n->r); if (!is_cmp(n->r->op) && n->r->op != N_NOT && n->r->op != N_ANDAND && n->r->op != N_OROR) { op(0x45); op(0x45); } }
    op(0x0B);
    return;
  case N_COND:
    gen_bool(n->c);
    op(0x04); op(t->kind == TSTRUCT ? I32 : t->kind == TVOID ? 0x40 : valtype(t));
    if (t->kind == TVOID) { gen_void(n->l); op(0x05); gen_void(n->r); }
    else { gen(n->l); op(0x05); gen(n->r); }
    op(0x0B);
    return;
  case N_COMMA: gen_void(n->l); gen(n->r); return;
  case N_ASSIGN: gen_assign(n, 1); return;
  case N_ASGOP: case N_POSTOP: gen_asgop(n, 1); return;
  case N_CAST:
    if (t->kind == TVOID) { gen_void(n->l); return; }
    gen(n->l);
    gen_cast(n->l->ty, t);
    return;
  case N_CALL: gen_call(n, 1); return;
  case N_BUILTIN: gen_builtin(n); return;
  case N_ZERO: case N_COPY: gen_void(n); return;
  }
  fatal("internal: cannot generate node %d", n->op);
}

static void gen_void(Node *n) {
  switch (n->op) {
  case N_NUM: case N_FNUM: case N_LVAR: case N_LADDR: case N_GADDR: return;
  case N_DEREF: case N_BITF: case N_SADDR: case N_NEG: case N_BNOT: case N_NOT: gen_void(n->l); return;
  case N_CAST: gen_void(n->l); return;
  case N_COMMA: gen_void(n->l); gen_void(n->r); return;
  case N_ASSIGN: gen_assign(n, 0); return;
  case N_ASGOP: case N_POSTOP: gen_asgop(n, 0); return;
  case N_CALL: gen_call(n, 0); return;
  case N_BUILTIN: gen_builtin(n); if (n->ty->kind != TVOID) op(0x1A); return;
  case N_COND:
    gen_bool(n->c);
    op(0x04); op(0x40); gen_void(n->l); op(0x05); gen_void(n->r); op(0x0B);
    return;
  case N_ANDAND: case N_OROR:
    gen_bool(n->l);
    if (n->op == N_OROR) op(0x45);
    op(0x04); op(0x40); gen_void(n->r); op(0x0B);
    return;
  case N_ZERO:
    if (n->c->op == N_NUM && n->r->op == N_NUM && !n->r->ival && n->c->ival <= 64 && simple_addr(n->l)) {
      int o = 0, size = n->c->ival;
      while (o < size) {
        int k = size - o >= 8 ? 8 : size - o >= 4 ? 4 : size - o >= 2 ? 2 : 1;
        int off = gen_addr(n->l);
        if (k == 8) { op(0x42); op(0); } else i32c(0);
        mem(k == 8 ? 0x37 : k == 4 ? 0x36 : k == 2 ? 0x3B : 0x3A, 0, off + o);
        o += k;
      }
      return;
    }
    gen(n->l); gen(n->r); gen(n->c); op(0xFC); b_u32(C, 11); op(0);
    return;
  case N_COPY:
    gen(n->l); gen(n->r);
    if (n->c->op == N_NUM && n->c->ival <= 64) copy_mem(n->c->ival, 1);
    else { gen(n->c); op(0xFC); b_u32(C, 10); op(0); op(0); }
    return;
  default:                        // arithmetic: keep only the side effects
    gen_void(n->l);
    gen_void(n->r);
  }
}

// ---------------------------------------------------------------- flow graph
static Block **order; static int norder;

static int nsucc(Block *b) { return b->term == J_JMP ? 1 : b->term == J_BR ? 2 : b->term == J_SWITCH ? b->ntab + 1 : 0; }
static Block **succ(Block *b, int i) {
  if (b->term == J_SWITCH) return i < b->ntab ? &b->tab[i] : &b->f;
  return i ? &b->f : &b->t;
}
static Block *thread(Block *b) {  // skip empty forwarding blocks
  for (int i = 0; i < 64 && !b->first && b->term == J_JMP && b->t != b; i++) b = b->t;
  return b;
}

static void compute_order(Block *entry, Block *all, int n) {
  Block **stack = alloc(n * sizeof(Block *)), **post = alloc(n * sizeof(Block *));
  int sp = 0, np = 0;
  for (Block *b = all; b; b = b->next) {
    b->state = b->iter = b->merge = b->loop = b->fwd = 0; b->rpo = -1;
    b->idom = b->child = b->sib = NULL;
  }
  stack[sp++] = entry;
  entry->state = 1;
  while (sp) {
    Block *b = stack[sp - 1];
    int k = nsucc(b);
    if (b->iter < k) {
      Block **s = succ(b, k - 1 - b->iter++);
      if (!(*s)->state) { (*s)->state = 1; stack[sp++] = *s; }
    } else { post[np++] = b; sp--; }
  }
  order = post;
  norder = np;
  for (int i = 0; i < np / 2; i++) { Block *t = post[i]; post[i] = post[np - 1 - i]; post[np - 1 - i] = t; }
  for (int i = 0; i < np; i++) post[i]->rpo = i;
}
static Block *intersect(Block *a, Block *b) {
  while (a != b) {
    while (a->rpo > b->rpo) a = a->idom;
    while (b->rpo > a->rpo) b = b->idom;
  }
  return a;
}
static int dominates(Block *a, Block *b) {
  while (b->rpo > a->rpo) b = b->idom;
  return a == b;
}
static void compute_dominators(Block *entry) {
  // Predecessor lists, packed into one array.
  int *at = alloc((norder + 1) * sizeof(int)), edges = 0;
  for (int i = 0; i < norder; i++)
    for (int k = 0, n = nsucc(order[i]); k < n; k++) { at[(*succ(order[i], k))->rpo]++; edges++; }
  Block **pred = alloc((edges + 1) * sizeof(Block *));
  for (int i = 0, sum = 0; i <= norder; i++) { int c = at[i]; at[i] = sum; sum += c; }
  int *fill = alloc((norder + 1) * sizeof(int));
  memcpy(fill, at, (norder + 1) * sizeof(int));
  for (int i = 0; i < norder; i++)
    for (int k = 0, n = nsucc(order[i]); k < n; k++) pred[fill[(*succ(order[i], k))->rpo]++] = order[i];
  entry->idom = entry;
  for (int changed = 1; changed;) {
    changed = 0;
    for (int i = 1; i < norder; i++) {
      Block *b = order[i], *d = NULL;
      for (int k = at[i]; k < at[i + 1]; k++)
        if (pred[k]->idom) d = d ? intersect(d, pred[k]) : pred[k];
      if (d != b->idom) { b->idom = d; changed = 1; }
    }
  }
}

// ---------------------------------------------------------------- structuring
typedef struct { int kind; Block *b; } Ctx;   // 0 if/other, 1 block before b, 2 loop at b
static Ctx *ctx; static int nctx, cctx;

static void push_ctx(int kind, Block *b) {
  ctx = grow(ctx, &cctx, nctx + 1, sizeof(Ctx));
  ctx[nctx].kind = kind; ctx[nctx++].b = b;
}
static int depth_of(Block *b, int back) {
  for (int i = nctx - 1; i >= 0; i--) if (ctx[i].b == b && ctx[i].kind == (back ? 2 : 1)) return nctx - 1 - i;
  fatal("internal: lost branch target in %s", G->name);
  return 0;
}
static int is_br(Block *from, Block *to) { return to->rpo <= from->rpo || to->merge; }
static void do_tree(Block *x);
static void do_branch(Block *from, Block *to) {
  if (is_br(from, to)) { op(0x0C); b_u32(C, depth_of(to, to->rpo <= from->rpo)); }
  else do_tree(to);
}
static void epilogue(void) { add_reloc(G, C->n, R_EPILOGUE, NULL, 0, 0); }

static void node_body(Block *x) {
  for (Node *n = x->first; n; n = n->next) { tmp_off = 0; gen_void(n); }
  tmp_off = 0;
  switch (x->term) {
  case J_JMP: do_branch(x, x->t); break;
  case J_BR:
    if (x->t == x->f) { gen_void(x->cond); do_branch(x, x->t); break; }
    if (is_br(x, x->t)) {
      gen_bool(x->cond);
      op(0x0D); b_u32(C, depth_of(x->t, x->t->rpo <= x->rpo));
      do_branch(x, x->f);
    } else if (is_br(x, x->f)) {
      Node *n = mk(N_NOT, ty_int, x->cond, 0);
      gen_bool(n);
      op(0x0D); b_u32(C, depth_of(x->f, x->f->rpo <= x->rpo));
      do_branch(x, x->t);
    } else {
      gen_bool(x->cond);
      op(0x04); op(0x40);
      push_ctx(0, NULL);
      do_branch(x, x->t);
      op(0x05);
      do_branch(x, x->f);
      op(0x0B);
      nctx--;
    }
    break;
  case J_SWITCH:
    gen(x->cond);
    op(0x0E); b_u32(C, x->ntab);
    for (int i = 0; i <= x->ntab; i++) { Block *s = *succ(x, i); b_u32(C, depth_of(s, s->rpo <= x->rpo)); }
    break;
  case J_RET:
    if (x->cond) gen(x->cond);
    else if (fty->base->kind != TSTRUCT && valtype(fty->base)) constant(fty->base, 0, 0);
    epilogue();
    op(0x0F);
    break;
  }
}

static void do_tree(Block *x) {
  int loops = 0;
  for (;;) {
    if (x->loop) { op(0x03); op(0x40); push_ctx(2, x); loops++; }
    // Merge nodes that x dominates follow it, nearest first.
    int base = nctx, n = 0;
    Block *y, *last = NULL;
    for (y = x->child; y; y = y->sib) { op(0x02); op(0x40); push_ctx(1, y); n++; }
    node_body(x);
    while (n--) {
      y = ctx[base + n].b;
      op(0x0B);
      nctx--;
      if (n) do_tree(y); else last = y;
    }
    if (!last) break;
    x = last;                     // tail call
  }
  while (loops--) { op(0x0B); nctx--; }
}

// Irreducible graphs get a dispatcher block that every jump goes through.
static void make_reducible(Block **entry, Block **all, int *n) {
  Sym *pc = new_temp(ty_int);
  int k = norder;
  Block *d = new_block(), **tab = alloc(k * sizeof(Block *));
  for (int i = 0; i < k; i++) tab[i] = order[i];
  d->term = J_SWITCH; d->tab = tab; d->ntab = k; d->f = tab[0];
  Node *v = mk(N_LVAR, ty_int, 0, 0);
  v->sym = pc;
  d->cond = v;
  Block *list = *all;
  *n += 1;
  for (int i = 0; i < k; i++) {
    Block *b = tab[i];
    if (b->term == J_SWITCH) { b->tab = memcpy(alloc((b->ntab + 1) * sizeof(Block *)), b->tab, b->ntab * sizeof(Block *)); }
    Block *memo_t = NULL, *memo_s = NULL;
    for (int j = 0, m = nsucc(b); j < m; j++) {
      Block **s = succ(b, j);
      if (*s == memo_t) { *s = memo_s; continue; }
      Block *stub = new_block();
      stub->first = stub->last = mk(N_ASSIGN, ty_int, v, mknum(ty_int, (*s)->rpo));
      stub->term = J_JMP; stub->t = d;
      memo_t = *s; memo_s = stub;
      *s = stub;
      stub->next = list; list = stub;
      *n += 1;
    }
  }
  d->next = list;
  list = d;
  Block *e = new_block();         // a fresh entry, so the loop has a preheader
  e->term = J_JMP; e->t = d;
  e->next = list;
  *n += 1;
  *all = e; *entry = e;
}

static int analyze(Block *entry, Block *all, int n) {
  compute_order(entry, all, n);
  compute_dominators(entry);
  for (int i = 0; i < norder; i++) {
    Block *b = order[i];
    for (int k = 0, m = nsucc(b); k < m; k++) {
      Block *s = *succ(b, k);
      if (s->rpo <= i) { if (!dominates(s, b)) return 0; s->loop = 1; }
      else { s->fwd++; if (b->term == J_SWITCH) s->merge = 1; }
    }
  }
  for (int i = 1; i < norder; i++) {
    Block *b = order[i];
    if (b->fwd > 1) b->merge = 1;
    if (b->merge) { b->sib = b->idom->child; b->idom->child = b; }  // descending order
  }
  return 1;
}

void gen_function(Glob *g, Type *ft, Sym **params, int np, Sym *sr, Sym *va, Block *entry, Block *all, int nb) {
  G = g; C = &g->code; fty = ft; sret = sr;
  nlocals = 0; free_tmps = NULL; frame = tmp_off = tmp_max = frame_used = 0;
  lt_count = lt_groups = 0; nctx = 0;
  if (sret) sret->slot = nlocals++;
  for (int i = 0; i < np; i++) params[i]->slot = nlocals++;
  if (va) va->slot = nlocals++;
  fp = new_temp(ty_int); tp = new_temp(ty_int);

  // Parameters that live in memory are copied there on entry.
  Node *pre = NULL, *tail = NULL;
  for (int i = 0; i < np; i++) {
    Sym *p = params[i];
    if (p->ty->kind == TSTRUCT) {
      // The caller made a private copy: use it in place through a pointer.
      Sym *a = new_temp(ty_int);
      a->slot = p->slot;
      p->slot = -1;
      Node *d = mk(N_LADDR, ty_int, 0, 0), *s = mk(N_LVAR, ty_int, 0, 0);
      d->sym = p; s->sym = a;
      Node *c = mk(N_COPY, params[i]->ty, d, s);
      c->c = mknum(ty_uint, p->ty->size);
      if (tail) tail->next = c; else pre = c;
      tail = c;
    } else if (p->addr_taken) {
      Sym *r = new_temp(p->ty);
      r->slot = p->slot;
      p->slot = -1;
      Node *l = mk(N_LVAR, p->ty, 0, 0), *s = mk(N_LVAR, p->ty, 0, 0);
      l->sym = p; s->sym = r;
      Node *c = mk(N_ASSIGN, p->ty, l, s);
      if (tail) tail->next = c; else pre = c;
      tail = c;
    }
  }

  for (Block *b = all; b; b = b->next) for (int i = 0, m = nsucc(b); i < m; i++) { Block **s = succ(b, i); *s = thread(*s); }
  if (!analyze(entry, all, nb)) {
    stat_irreducible++;
    make_reducible(&entry, &all, &nb);
    if (!analyze(entry, all, nb)) fatal("internal: irreducible flow in %s", g->name);
  }
  for (Node *n = pre; n; n = n->next) gen_void(n);
  do_tree(entry);
  op(0x00);                       // every path has returned
  if (lt_count) { b_u32(&g->locals, lt_count); b_byte(&g->locals, lt_type); lt_groups++; }

  // Build the prologue now that the frame size is known.
  int vars = (frame + 15) & ~15, total = (vars + tmp_max + 15) & ~15;
  g->frame = frame_used;
  Buf old = g->locals, nw = {0, 0, 0};
  int extra = 0, need_osp = frame_used;
  if (need_osp) extra = 1;
  b_u32(&nw, lt_groups + extra);
  b_bytes(&nw, old.p, old.n);
  if (extra) { b_u32(&nw, 1); b_byte(&nw, I32); }
  g->align = nlocals;             // the local that keeps the caller's sp
  if (frame_used) {
    Buf *sv = C;
    C = &nw;
    op(0x23); op(0); ltee(nlocals);
    if (total) { i32c(total); op(0x6B); }
    if (fp->slot >= 0) ltee(fp->slot);
    if (tp->slot >= 0) {
      if (fp->slot < 0) { ltee(tp->slot); if (vars) { lget(tp->slot); i32c(vars); op(0x6A); lset(tp->slot); } }
      else { lget(fp->slot); if (vars) { i32c(vars); op(0x6A); } lset(tp->slot); }
    }
    op(0x24); op(0);
    C = sv;
  }
  free(old.p);
  g->locals = nw;
}
