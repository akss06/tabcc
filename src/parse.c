// Parser and type checker. Expressions become trees; statements go straight
// into basic blocks, which flow.c turns back into structured WebAssembly.
#include "tabcc.h"

static Tok *tok, *ahead;
static int depth;                 // 0 at file scope
static Sym *scope;                // symbols of the current scope, newest first

static Type T[TPTR];
Type *ty_int, *ty_uint, *ty_llong;
#define ty_void   (&T[TVOID])
#define ty_char   (&T[TCHAR])
#define ty_double (&T[TDOUBLE])
#define ty_ulong  (&T[TULONG])

// current function
static Type *cur_fty;
static Glob *cur_glob;
static Block *blk, *blocks;
static int nblocks;
static Sym *cur_sret, *cur_va;
static Block *brk, *cont;
typedef struct Case { i64 lo, hi; Block *b; } Case;
typedef struct Switch { struct Switch *up; Type *ty; Case *c; int n, cap; Block *def; } Switch;
static Switch *cur_switch;
typedef struct Label { struct Label *next; Ident *id; Block *b; int defined; Tok *tok; } Label;
static Label *labels;

static Node *expr(void), *assign(void), *cast_expr(void), *unary(void);
static Type *typename_(void);
static void statement(void);
static Type *declspec(int *storage, int *algn, int *isinline, int *isexport);
typedef struct Deriv { struct Deriv *next; int kind; Type *t; int len; } Deriv;
static Type *declarator(Type *base, Ident **name);
static Node *local_init(Sym *s, Type **pty);

// ---------------------------------------------------------------- tokens
static void next(void) {
  if (ahead) { tok = ahead; ahead = NULL; }
  else tok = pp_next();
  if (tok->kind == T_PUNCT && tok->op == 1) error_at(tok, "unterminated string or character literal");
}
static Tok *peek(void) { if (!ahead) ahead = pp_next(); return ahead; }
static int is(int op) { return tok->kind == T_PUNCT && tok->op == op; }
static int is_kw(int k) { return tok->kind == T_ID && tok->id->kw == k; }
static int eat(int op) { if (is(op)) { next(); return 1; } return 0; }
static int eat_kw(int k) { if (is_kw(k)) { next(); return 1; } return 0; }
static void need(int op) {
  if (is(op)) { next(); return; }
  error_at(tok, "expected '%c' before '%s'", op, tok_text(tok));
}

// ---------------------------------------------------------------- types
static void init_types(void) {
  static int size[] = {1,1,1,1,1,2,2,4,4,4,4,8,8,4,8,8};
  for (int i = 0; i < TPTR; i++) {
    T[i].kind = i; T[i].size = T[i].align = size[i]; T[i].complete = i != TVOID;
  }
  T[TBOOL].uns = T[TUCHAR].uns = T[TUSHORT].uns = T[TUINT].uns = T[TULONG].uns = T[TULLONG].uns = 1;
  ty_int = &T[TINT]; ty_uint = &T[TUINT]; ty_llong = &T[TLLONG];
}
static Type *ptr_to(Type *t) {
  if (t->ptr) return t->ptr;
  Type *p = alloc(sizeof(Type));
  p->kind = TPTR; p->size = p->align = 4; p->base = t; p->uns = 1; p->complete = 1;
  return t->ptr = p;
}
static Type *array_of(Type *t, int n) {
  Type *a = alloc(sizeof(Type));
  a->kind = TARRAY; a->base = t; a->len = n; a->align = t->align;
  a->size = n < 0 ? 0 : t->size * n; a->complete = n >= 0;
  return a;
}
static int is_int(Type *t) { return t->kind >= TBOOL && t->kind <= TULLONG; }
static int is_flo(Type *t) { return t->kind >= TFLOAT && t->kind <= TLDOUBLE; }
static int is_num(Type *t) { return t->kind >= TBOOL && t->kind <= TLDOUBLE; }
static int is_ptr(Type *t) { return t->kind == TPTR; }
static int is_scalar(Type *t) { return is_num(t) || is_ptr(t); }

static int same_type(Type *a, Type *b) {
  if (a == b) return 1;
  if (a->kind != b->kind) return 0;
  switch (a->kind) {
  case TPTR: return same_type(a->base, b->base);
  case TARRAY: return same_type(a->base, b->base) && (a->len == b->len || a->len < 0 || b->len < 0);
  case TSTRUCT: return 0;
  case TFUNC:
    if (!same_type(a->base, b->base)) return 0;
    if (a->oldstyle || b->oldstyle) return 1;
    if (a->nparams != b->nparams || a->variadic != b->variadic) return 0;
    for (int i = 0; i < a->nparams; i++) if (!same_type(a->params[i], b->params[i])) return 0;
  }
  return 1;
}
int valtype(Type *t) {
  switch (t->kind) {
  case TVOID: return 0;
  case TLLONG: case TULLONG: return 0x7E;
  case TFLOAT: return 0x7D;
  case TDOUBLE: case TLDOUBLE: return 0x7C;
  }
  return 0x7F;
}
int func_sig(Type *f) {
  u8 *p = alloc(f->nparams + 2);
  int n = 0, ret = valtype(f->base);
  if (f->base->kind == TSTRUCT) { p[n++] = 0x7F; ret = 0; }
  for (int i = 0; i < f->nparams; i++) p[n++] = valtype(f->params[i]);
  if (f->variadic) p[n++] = 0x7F;
  return sig_intern(p, n, ret);
}

// ---------------------------------------------------------------- scopes
static Sym *declare(Ident *id, int kind, Type *ty) {
  Sym *s = alloc(sizeof(Sym));
  s->id = id; s->kind = kind; s->ty = ty; s->depth = depth;
  s->slot = s->off = -1;
  if (id) {
    Sym **slot = kind == S_TAG ? &id->tag : &id->sym;
    s->prev = *slot;
    *slot = s;
    s->snext = scope;
    scope = s;
  }
  return s;
}
static void leave_scope(Sym *mark) {
  for (; scope != mark; scope = scope->snext) {
    if (scope->kind == S_TAG) scope->id->tag = scope->prev;
    else scope->id->sym = scope->prev;
  }
}
Sym *new_temp(Type *ty) {
  Sym *s = alloc(sizeof(Sym));
  s->ty = ty; s->slot = s->off = -1;
  return s;
}

// ---------------------------------------------------------------- nodes
Node *mk(int op, Type *ty, Node *l, Node *r) {
  Node *n = alloc(sizeof(Node));
  n->op = op; n->ty = ty; n->l = l; n->r = r;
  return n;
}
static i64 fit(Type *t, i64 v) {    // wrap a value to a type's range
  switch (t->kind) {
  case TBOOL: return v != 0;
  case TCHAR: case TSCHAR: return (signed char)v;
  case TUCHAR: return (u8)v;
  case TSHORT: return (short)v;
  case TUSHORT: return (unsigned short)v;
  case TINT: case TLONG: return (int)v;
  case TUINT: case TULONG: case TPTR: return (u32)v;
  }
  return v;
}
Node *mknum(Type *ty, i64 v) { Node *n = mk(N_NUM, ty, 0, 0); n->ival = fit(ty, v); return n; }
static Node *mkflo(Type *ty, double v) {
  Node *n = mk(N_FNUM, ty, 0, 0);
  n->fval = ty->kind == TFLOAT ? (float)v : v;
  return n;
}
static Node *mklvar(Sym *s) {
  Node *n = mk(N_LVAR, s->ty, 0, 0);
  n->sym = s;
  return n;
}
static Node *mkladdr(Sym *s, int off) {
  Node *n = mk(N_LADDR, ptr_to(s->ty), 0, 0);
  s->addr_taken = 1;
  n->sym = s; n->ival = off;
  return n;
}
static Node *mkgaddr(Glob *g, Type *pointee) {
  Node *n = mk(N_GADDR, ptr_to(pointee), 0, 0);
  n->g = g;
  return n;
}
static Node *deref(Node *addr, Type *ty) { return mk(N_DEREF, ty, addr, 0); }
static int is_const(Node *n) { return n->op == N_NUM || n->op == N_FNUM; }

static Node *conv(Node *n, Type *ty);

static Node *addr_of(Node *n) {   // address of an lvalue or struct value
  Node *a;
  switch (n->op) {
  case N_DEREF:
    a = mk(0, 0, 0, 0);
    *a = *n->l;
    a->next = NULL;
    if (a->op == N_NUM || a->op == N_LADDR || a->op == N_GADDR || a->op == N_ADD) { a->ty = ptr_to(n->ty); return a; }
    return conv(n->l, ptr_to(n->ty));
  case N_LVAR: return mkladdr(n->sym, 0);
  }
  if (n->ty->kind == TSTRUCT || n->ty->kind == TARRAY) return mk(N_SADDR, ptr_to(n->ty), n, 0);
  return NULL;
}

static Node *rv(Node *n) {        // array and function to pointer conversion
  if (n->ty->kind == TARRAY) { Node *a = addr_of(n); a->ty = ptr_to(n->ty->base); return a; }
  if (n->ty->kind == TFUNC) { Node *a = addr_of(n); a->ty = ptr_to(n->ty); return a; }
  return n;
}

static int is_small(Type *t) { return t->size < 4; }

static Node *conv(Node *n, Type *ty) {
  Type *from = n->ty;
  if (from == ty) return n;
  if (ty->kind == TVOID) return mk(N_CAST, ty, n, 0);
  if (n->op == N_NUM) {
    if (is_flo(ty)) return mkflo(ty, from->uns ? (double)(u64)n->ival : (double)n->ival);
    return mknum(ty, n->ival);
  }
  if (n->op == N_FNUM) {
    if (is_flo(ty)) return mkflo(ty, n->fval);
    if (ty->kind == TBOOL) return mknum(ty, n->fval != 0);
    if (ty->kind == TULLONG) return mknum(ty, n->fval < 0 ? (i64)n->fval : (i64)(u64)n->fval);
    return mknum(ty, (i64)n->fval);
  }
  if (from->kind == TSTRUCT || ty->kind == TSTRUCT || !is_scalar(from) || !is_scalar(ty))
    error_at(tok, "cannot convert between these types");
  if (n->op == N_GADDR && ty->kind == TBOOL) return mknum(ty, 1);
  if ((n->op == N_GADDR || n->op == N_LADDR || n->op == N_ADD || n->op == N_CAST) &&
      ty->size == 4 && from->size == 4 && !is_flo(ty) && !is_flo(from)) {
    Node *a = mk(0, 0, 0, 0);     // same bits, new label
    *a = *n;
    a->ty = ty;
    if (n->op == N_CAST) { a = mk(N_CAST, ty, n, 0); }
    else return a;
    return a;
  }
  return mk(N_CAST, ty, n, 0);
}

static Type *promoted(Type *t) { return is_int(t) && t->kind < TINT ? ty_int : t; }
static Node *promote(Node *n) {
  n = rv(n);
  if (n->op == N_BITF && n->f->bitw < 32 ) return conv(n, ty_int);
  if (n->op == N_BITF && n->ty->is_enum) return conv(n, ty_uint);
  return conv(n, promoted(n->ty));
}
static Type *common(Type *a, Type *b) {
  if (is_flo(a) || is_flo(b)) {
    if (a->kind >= TDOUBLE && is_flo(a)) return ty_double;
    if (b->kind >= TDOUBLE && is_flo(b)) return ty_double;
    return &T[TFLOAT];
  }
  a = promoted(a); b = promoted(b);
  int k = a->kind > b->kind ? a->kind : b->kind;
  int u = (a->uns && a->size == T[k].size) || (b->uns && b->size == T[k].size);
  if (u && !T[k].uns) k++;
  return &T[k];
}

static Node *fold(int op, Type *ty, Node *l, Node *r) {
  if (l->op == N_NUM && r->op == N_NUM) {
    i64 a = l->ival, b = r->ival, v;
    u64 x = a, y = b;
    int u = l->ty->uns, bits = ty->size == 8 ? 63 : 31;
    switch (op) {
    case N_ADD: v = x + y; break;
    case N_SUB: v = x - y; break;
    case N_MUL: v = x * y; break;
    case N_DIV: case N_MOD:
      if (!b) return NULL;
      if (b == -1 && !u) v = op == N_DIV ? (i64)(0 - x) : 0;
      else if (op == N_DIV) v = u ? (i64)(x / y) : a / b;
      else v = u ? (i64)(x % y) : a % b;
      break;
    case N_AND: v = a & b; break;
    case N_OR: v = a | b; break;
    case N_XOR: v = a ^ b; break;
    case N_SHL: v = x << (b & bits); break;
    case N_SHR: v = u ? (i64)(x >> (b & bits)) : a >> (b & bits); break;
    case N_EQ: v = a == b; break;
    case N_NE: v = a != b; break;
    case N_LT: v = u ? x < y : a < b; break;
    case N_LE: v = u ? x <= y : a <= b; break;
    case N_GT: v = u ? x > y : a > b; break;
    case N_GE: v = u ? x >= y : a >= b; break;
    default: return NULL;
    }
    return mknum(ty, v);
  }
  if (l->op == N_FNUM && r->op == N_FNUM) {
    double a = l->fval, b = r->fval;
    switch (op) {
    case N_ADD: return mkflo(ty, a + b);
    case N_SUB: return mkflo(ty, a - b);
    case N_MUL: return mkflo(ty, a * b);
    case N_DIV: return mkflo(ty, a / b);
    case N_EQ: return mknum(ty, a == b);
    case N_NE: return mknum(ty, a != b);
    case N_LT: return mknum(ty, a < b);
    case N_LE: return mknum(ty, a <= b);
    case N_GT: return mknum(ty, a > b);
    case N_GE: return mknum(ty, a >= b);
    }
    return NULL;
  }
  if (r->op != N_NUM) return NULL;
  i64 c = r->ival;
  if (op == N_SUB && ty->size == 4 && (l->op == N_GADDR || l->op == N_LADDR || l->op == N_ADD)) { op = N_ADD; c = (int)(0 - (u32)c); }
  if (op == N_ADD) {
    if (!c && l->ty->size == ty->size) return conv(l, ty);
    if (l->op == N_GADDR || l->op == N_LADDR || (l->op == N_ADD && l->r->op == N_NUM && l->ty->size == ty->size)) {
      Node *n = mk(0, 0, 0, 0);
      *n = *l;
      n->ty = ty;
      if (l->op == N_ADD) n->r = mknum(r->ty, l->r->ival + c);
      else n->ival = (int)((u32)n->ival + (u32)c);
      return n;
    }
  }
  if ((op == N_MUL || op == N_DIV) && c == 1) return conv(l, ty);
  if ((op == N_SHL || op == N_SHR || op == N_SUB || op == N_OR || op == N_XOR) && c == 0) return conv(l, ty);
  return NULL;
}

static Node *arith(int op, Type *ty, Node *l, Node *r) {
  Node *f = fold(op, ty, l, r);
  return f ? f : mk(op, ty, l, r);
}

static Node *ptr_add(Node *p, Node *i, int sub) {
  Type *e = p->ty->base;
  int size = e->kind == TVOID || e->kind == TFUNC ? 1 : e->size;
  if (!size && !(e->kind == TSTRUCT && e->complete) && !(e->kind == TARRAY && e->complete)) error_at(tok, "arithmetic on a pointer to an incomplete type");
  if (i->ty->size == 8) i = conv(i, ty_int);
  i = conv(i, ty_int);
  // (i + c) * size becomes i * size + c * size, so the constant can fold away
  Node *c = NULL;
  if (i->op == N_ADD && i->r->op == N_NUM) { c = mknum(ty_int, i->r->ival * size); i = i->l; if (i->ty != ty_int) i = conv(i, ty_int); }
  else if (i->op == N_SUB && i->r->op == N_NUM) { c = mknum(ty_int, -i->r->ival * size); i = i->l; if (i->ty != ty_int) i = conv(i, ty_int); }
  i = arith(N_MUL, ty_int, i, mknum(ty_int, size));
  Node *n = arith(sub ? N_SUB : N_ADD, p->ty, p, i);
  if (c) n = arith(sub ? N_SUB : N_ADD, p->ty, n, c);
  return n;
}

static int is_null(Node *n) { return n->op == N_NUM && !n->ival; }

static Node *binary(int op, Node *l, Node *r, Tok *at) {
  l = promote(l); r = promote(r);
  Type *lt = l->ty, *rt = r->ty;
  if (!is_scalar(lt) || !is_scalar(rt)) error_at(at, "invalid operands to '%s'", tok_text(at));
  switch (op) {
  case N_SHL: case N_SHR:
    if (!is_int(lt) || !is_int(rt)) break;
    return arith(op, lt, l, conv(r, lt));
  case N_ADD:
    if (is_ptr(lt) && is_int(rt)) return ptr_add(l, r, 0);
    if (is_int(lt) && is_ptr(rt)) return ptr_add(r, l, 0);
    if (is_num(lt) && is_num(rt)) break;
    error_at(at, "invalid operands to '+'");
  case N_SUB:
    if (is_ptr(lt) && is_int(rt)) return ptr_add(l, r, 1);
    if (is_ptr(lt) && is_ptr(rt)) {
      int size = lt->base->kind == TVOID || lt->base->kind == TFUNC ? 1 : lt->base->size;
      if (l->op == N_GADDR && r->op == N_GADDR && l->g == r->g) return mknum(ty_int, (l->ival - r->ival) / (size ? size : 1));
      Node *d = arith(N_SUB, &T[TLONG], conv(l, &T[TLONG]), conv(r, &T[TLONG]));
      return size > 1 ? arith(N_DIV, &T[TLONG], d, mknum(&T[TLONG], size)) : d;
    }
    if (is_ptr(rt)) error_at(at, "invalid operands to '-'");
    break;
  case N_EQ: case N_NE: case N_LT: case N_LE: case N_GT: case N_GE:
    if (is_ptr(lt) || is_ptr(rt)) {
      if (is_flo(lt) || is_flo(rt)) error_at(at, "invalid operands to '%s'", tok_text(at));
      Type *u = ty_ulong;
      if (is_null(r) && l->op == N_GADDR && (op == N_EQ || op == N_NE)) return mknum(ty_int, op == N_NE);
      if (l->op == N_GADDR && r->op == N_GADDR && l->g == r->g) { l = mknum(ty_int, l->ival); r = mknum(ty_int, r->ival); return arith(op, ty_int, l, r); }
      return arith(op, ty_int, conv(l, u), conv(r, u));
    } else {
      Type *c = common(lt, rt);
      return arith(op, ty_int, conv(l, c), conv(r, c));
    }
  case N_MOD: case N_AND: case N_OR: case N_XOR:
    if (!is_int(lt) || !is_int(rt)) error_at(at, "invalid operands to '%s'", tok_text(at));
  }
  if (!is_num(lt) || !is_num(rt)) error_at(at, "invalid operands to '%s'", tok_text(at));
  Type *c = common(lt, rt);
  l = conv(l, c); r = conv(r, c);
  if ((op == N_ADD || op == N_MUL) && l->op == N_NUM && r->op != N_NUM) { Node *t = l; l = r; r = t; }
  return arith(op, c, l, r);
}

static int truth(Node *n) {       // 0, 1, or -1 when unknown
  if (n->op == N_NUM) return n->ival != 0;
  if (n->op == N_FNUM) return n->fval != 0;
  if (n->op == N_GADDR || n->op == N_LADDR) return 1;
  return -1;
}
static Node *scalar(Node *n, Tok *at) {
  n = rv(n);
  if (!is_scalar(n->ty)) error_at(at, "a scalar value is needed here");
  return n;
}
static Node *mknot(Node *n) {
  int t = truth(n);
  if (t >= 0) return mknum(ty_int, !t);
  return mk(N_NOT, ty_int, n, 0);
}
static Node *comma(Node *a, Node *b) {
  if (!a) return b;
  if (!b) return a;
  return mk(N_COMMA, b->ty, a, b);
}

static int is_lval(Node *n) { return n->op == N_LVAR || n->op == N_DEREF || n->op == N_BITF; }

static Node *assign_to(Node *l, Node *r, Tok *at) {
  if (!is_lval(l) || l->ty->kind == TARRAY || l->ty->kind == TFUNC) error_at(at, "this cannot be assigned to");
  if (l->ty->kind == TSTRUCT) {
    if (r->ty != l->ty) error_at(at, "assignment between different types");
    return mk(N_ASSIGN, l->ty, l, r);
  }
  r = rv(r);
  if (!is_scalar(r->ty)) error_at(at, r->ty->kind == TVOID ? "void value used" : "cannot assign this value to a scalar");
  if ((is_ptr(l->ty) && is_flo(r->ty)) || (is_flo(l->ty) && is_ptr(r->ty))) error_at(at, "cannot convert between pointer and floating point");
  return mk(N_ASSIGN, l->ty, l, conv(r, l->ty));
}

static Node *assign_op(Node *l, int op, Node *r, Tok *at, int post) {
  if (!is_lval(l) || !is_scalar(l->ty)) error_at(at, "this cannot be assigned to");
  r = scalar(r, at);
  Type *ct;
  if (is_ptr(l->ty)) {
    if ((op != N_ADD && op != N_SUB) || !is_int(r->ty)) error_at(at, "invalid operands to '%s'", tok_text(at));
    int size = l->ty->base->kind == TVOID || l->ty->base->kind == TFUNC ? 1 : l->ty->base->size;
    if (!size) error_at(at, "arithmetic on a pointer to an incomplete type");
    r = arith(N_MUL, ty_int, conv(r, ty_int), mknum(ty_int, size));
    ct = ty_int;
  } else if (op == N_SHL || op == N_SHR) {
    if (!is_int(l->ty) || !is_int(r->ty)) error_at(at, "invalid operands to '%s'", tok_text(at));
    ct = l->op == N_BITF && l->f->bitw < 32 ? ty_int : promoted(l->ty);
    r = conv(r, ct);
  } else {
    if (is_ptr(r->ty) || ((op == N_MOD || op == N_AND || op == N_OR || op == N_XOR) && !(is_int(l->ty) && is_int(r->ty))))
      error_at(at, "invalid operands to '%s'", tok_text(at));
    ct = common(l->op == N_BITF && l->f->bitw < 32 ? ty_int : l->ty, promote(r)->ty);
    r = conv(promote(r), ct);
  }
  Node *n = mk(post ? N_POSTOP : N_ASGOP, l->ty, l, r);
  n->sub = op; n->cty = ct;
  return n;
}

// ---------------------------------------------------------------- literals
static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
static char *escape(char *p, u32 *out, Tok *at) {   // p is just past the backslash
  int c = *p++;
  u32 v = 0;
  switch (c) {
  case 'n': v = 10; break; case 't': v = 9; break; case 'r': v = 13; break;
  case 'a': v = 7; break; case 'b': v = 8; break; case 'f': v = 12; break;
  case 'v': v = 11; break; case 'e': v = 27; break;
  case 'x':
    if (hexval(*p) < 0) error_at(at, "\\x needs hex digits");
    while (hexval(*p) >= 0) v = v * 16 + hexval(*p++);
    break;
  case 'u': case 'U':
    for (int i = c == 'u' ? 4 : 8; i && hexval(*p) >= 0; i--) v = v * 16 + hexval(*p++);
    v |= 0x80000000u;             // a code point, not a raw byte
    break;
  default:
    if (c >= '0' && c <= '7') {
      v = c - '0';
      for (int i = 0; i < 2 && *p >= '0' && *p <= '7'; i++) v = v * 8 + *p++ - '0';
    } else v = (u8)c;
  }
  *out = v;
  return p;
}
static char *utf8_get(char *p, u32 *out) {
  u8 c = *p++;
  u32 v = c;
  int n = 0;
  if (c >= 0xF0) { v = c & 7; n = 3; } else if (c >= 0xE0) { v = c & 15; n = 2; } else if (c >= 0xC0) { v = c & 31; n = 1; }
  while (n-- && ((u8)*p & 0xC0) == 0x80) v = v << 6 | (*p++ & 63);
  *out = v;
  return p;
}
static void utf8_put(Buf *b, u32 v) {
  if (v < 0x80) { b_byte(b, v); return; }
  if (v < 0x800) b_byte(b, 0xC0 | v >> 6);
  else {
    if (v < 0x10000) b_byte(b, 0xE0 | v >> 12);
    else { b_byte(b, 0xF0 | v >> 18); b_byte(b, 0x80 | (v >> 12 & 63)); }
    b_byte(b, 0x80 | (v >> 6 & 63));
  }
  b_byte(b, 0x80 | (v & 63));
}
i64 parse_char(Tok *t) {
  char *p = t->s, *e = t->s + t->len - 1;
  int wide = 0;
  while (*p != '\'') { if (*p != 'u' || p[1] != '8') wide = 1; p++; }
  p++;
  if (p == e) error_at(t, "empty character constant");
  u32 v = 0, c;
  int n = 0;
  while (p < e) {
    if (*p == '\\') p = escape(p + 1, &c, t);
    else if (wide) p = utf8_get(p, &c);
    else c = (u8)*p++;
    if (wide) { v = c & 0x7FFFFFFF; continue; }
    v = v << 8 | (c & 255);
    n++;
  }
  if (wide) return (int)v;
  return n == 1 ? (signed char)v : (int)v;
}

static Node *number(Tok *t) {
  char *s = tok_text(t), *e;
  int hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
  int flo = 0;
  for (char *p = s; *p; p++) if (*p == '.' || (hex ? (*p == 'p' || *p == 'P') : (*p == 'e' || *p == 'E'))) flo = 1;
  if (flo) {
    double d = strtod(s, &e);
    Type *ty = ty_double;
    if (*e == 'f' || *e == 'F') { ty = &T[TFLOAT]; e++; }
    else if (*e == 'l' || *e == 'L') { ty = &T[TLDOUBLE]; e++; }
    if (*e) error_at(t, "bad number '%s'", s);
    return mkflo(ty, d);
  }
  u64 v;
  int dec = 0;
  if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) v = strtoull(s + 2, &e, 2);
  else { v = strtoull(s, &e, 0); dec = s[0] != '0'; }
  int u = 0, l = 0;
  for (; *e; e++) {
    if ((*e == 'u' || *e == 'U') && !u) u = 1;
    else if ((*e == 'l' || *e == 'L') && !l) { l = 1; if (e[1] == *e) { l = 2; e++; } }
    else error_at(t, "bad number '%s'", s);
  }
  int k;
  if (l == 2 || v > 0xFFFFFFFFu) k = u || (v >> 63) ? TULLONG : TLLONG;
  else if (v > 0x7FFFFFFF) k = u ? (l ? TULONG : TUINT) : dec ? TLLONG : (l ? TULONG : TUINT);
  else k = l ? (u ? TULONG : TLONG) : (u ? TUINT : TINT);
  return mknum(&T[k], v);
}

static Buf strbuf;
static Type *string_lit(void) {   // adjacent literals, decoded into strbuf
  Type *el = ty_char;
  strbuf.n = 0;
  int first = 1;
  while (tok->kind == T_STR) {
    char *p = tok->s, *e = tok->s + tok->len - 1;
    int k = *p == 'L' ? TINT : *p == 'U' ? TUINT : *p == 'u' && p[1] != '8' ? TUSHORT : TCHAR;
    if (k != TCHAR && first) el = &T[k];
    first = 0;
    while (*p != '"') p++;
    p++;
    while (p < e) {
      u32 c;
      int esc = 0;
      if (*p == '\\') { p = escape(p + 1, &c, tok); esc = 1; }
      else if (el != ty_char) p = utf8_get(p, &c);
      else c = (u8)*p++;
      if (el == ty_char) {
        if (esc && (c & 0x80000000u)) utf8_put(&strbuf, c & 0x7FFFFFFF);
        else b_byte(&strbuf, c);
      } else {
        c &= 0x7FFFFFFF;
        for (int i = 0; i < el->size; i++) b_byte(&strbuf, c >> (i * 8));
      }
    }
    next();
  }
  for (int i = 0; i < el->size; i++) b_byte(&strbuf, 0);
  return array_of(el, strbuf.n / el->size);
}

typedef struct StrEnt { struct StrEnt *next; Glob *g; } StrEnt;
static StrEnt *strtab[4096];
static Node *string_node(void) {
  Type *ty = string_lit();
  u32 h = 5381;
  for (int i = 0; i < strbuf.n; i++) h = h * 33 ^ strbuf.p[i];
  StrEnt *e;
  for (e = strtab[h & 4095]; e; e = e->next)
    if (e->g->size == strbuf.n && e->g->align == ty->align && !memcmp(e->g->data, strbuf.p, strbuf.n)) break;
  if (!e) {
    Glob *g = new_glob(NULL, ".str");
    g->size = strbuf.n; g->align = ty->align; g->defined = g->rodata = 1;
    g->data = alloc(strbuf.n);
    memcpy(g->data, strbuf.p, strbuf.n);
    e = alloc(sizeof(StrEnt));
    e->g = g; e->next = strtab[h & 4095];
    strtab[h & 4095] = e;
  }
  return deref(mkgaddr(e->g, ty), ty);
}

// ---------------------------------------------------------------- expressions
static i64 const_int(void) {
  Tok *t = tok;
  Node *n = cast_expr();
  n = ternary_rest(n);
  if (n->op != N_NUM) error_at(t, "an integer constant is needed here");
  return n->ival;
}

static Field *find_field(Type *s, Ident *id, int *off) {
  for (Field *f = s->fields; f; f = f->next) {
    if (f->id == id) { *off = f->off; return f; }
    if (!f->id && f->ty->kind == TSTRUCT) {
      int o;
      Field *g = find_field(f->ty, id, &o);
      if (g) { *off = f->off + o; return g; }
    }
  }
  return NULL;
}

static Node *member(Node *s, Tok *at) { // s is a struct-typed node; tok is the name
  int off;
  if (s->ty->kind != TSTRUCT) error_at(at, "'%s' needs a struct or union", tok_text(at));
  if (tok->kind != T_ID) error_at(tok, "expected a member name");
  if (!s->ty->complete) error_at(at, "struct %s is incomplete", s->ty->tag ? s->ty->tag->name : "");
  Field *f = find_field(s->ty, tok->id, &off);
  if (!f) error_at(tok, "%s has no member named '%s'", s->ty->tag ? s->ty->tag->name : "this struct", tok->id->name);
  next();
  Node *a = arith(N_ADD, ptr_to(f->ty), conv(addr_of(s), ptr_to(f->ty)), mknum(ty_int, off));
  if (f->bitw) {
    Node *n = mk(N_BITF, f->ty, a, 0);
    n->f = f;
    return n;
  }
  return deref(a, f->ty);
}

static Node *deref_ptr(Node *p, Tok *at) {
  p = rv(p);
  if (!is_ptr(p->ty)) error_at(at, "this is not a pointer");
  if (p->ty->base->kind == TVOID) { return deref(p, ty_void); }
  return deref(p, p->ty->base);
}

static Node *call(Node *f, Tok *at) {
  f = rv(f);
  if (!is_ptr(f->ty) || f->ty->base->kind != TFUNC) error_at(at, "this is not a function");
  Type *ft = f->ty->base;
  Node head, *tail = &head;
  int n = 0, cap = 0;
  u8 *sg = NULL;
  int np = 0;
  head.next = NULL;
  if (ft->base->kind == TSTRUCT) { sg = grow(sg, &cap, np + 1, 1); sg[np++] = 0x7F; }
  while (!is(')')) {
    Tok *t = tok;
    Node *a = rv(assign());
    if (a->ty->kind == TVOID) error_at(t, "void value passed as an argument");
    if (n < ft->nparams && !ft->oldstyle) {
      Type *pt = ft->params[n];
      if (pt->kind == TSTRUCT) { if (a->ty != pt) error_at(t, "argument %d has the wrong type", n + 1); }
      else {
        if (!is_scalar(a->ty) || (is_ptr(pt) && is_flo(a->ty)) || (is_flo(pt) && is_ptr(a->ty))) error_at(t, "argument %d has the wrong type", n + 1);
        a = conv(a, pt);
      }
    } else if (!ft->variadic && !ft->oldstyle) error_at(t, "too many arguments, expected %d", ft->nparams);
    else if (a->ty->kind != TSTRUCT) {
      a = promote(a);
      if (a->ty->kind == TFLOAT) a = conv(a, ty_double);
    }
    if (n < ft->nparams || ft->oldstyle) { sg = grow(sg, &cap, np + 1, 1); sg[np++] = valtype(a->ty); }
    if (a->next) { Node *c = mk(0, 0, 0, 0); *c = *a; a = c; }
    a->next = NULL;
    tail = tail->next = a;
    n++;
    if (!eat(',')) break;
  }
  need(')');
  if (n < ft->nparams && !ft->oldstyle) error_at(at, "too few arguments, expected %d", ft->nparams);
  if (ft->variadic) { sg = grow(sg, &cap, np + 1, 1); sg[np++] = 0x7F; }
  Node *c = mk(N_CALL, ft->base, f, head.next);
  c->cty = ft;
  c->ival = ft->oldstyle ? n : ft->nparams;
  c->sub = sig_intern(sg, np, ft->base->kind == TSTRUCT ? 0 : valtype(ft->base));
  if (ft->base->kind != TVOID && !ft->base->complete) error_at(at, "function returns an incomplete type");
  return c;
}

static struct { char *name; int op; int args; int k; } builtins[] = {
  {"alloca", B_ALLOCA, 1, TINT}, {"sqrt", B_SQRT, 1, TDOUBLE}, {"floor", B_FLOOR, 1, TDOUBLE},
  {"ceil", B_CEIL, 1, TDOUBLE}, {"trunc", B_TRUNC, 1, TDOUBLE}, {"rint", B_NEAREST, 1, TDOUBLE},
  {"fabs", B_FABS, 1, TDOUBLE}, {"copysign", B_COPYSIGN, 2, TDOUBLE},
  {"clz", B_CLZ, 1, TUINT}, {"ctz", B_CTZ, 1, TUINT}, {"popcount", B_POPCNT, 1, TUINT},
  {"clzll", B_CLZLL, 1, TULLONG}, {"ctzll", B_CTZLL, 1, TULLONG}, {"popcountll", B_POPCNTLL, 1, TULLONG},
  {"trap", B_TRAP, 0, 0}, {"unreachable", B_TRAP, 0, 0}, {"abort", B_TRAP, 0, 0},
  {"memory_size", B_MEMSIZE, 0, 0}, {"memory_grow", B_MEMGROW, 1, TINT},
  {0, 0, 0, 0}
};

static Node *va_step(Node *ap, Type *ty) {
  int size = ty->size < 4 ? 4 : (ty->size + 3) & ~3;
  Node *pre = NULL;
  if (ty->align == 8) {           // round ap up to 8
    Node *a = arith(N_ADD, ty_int, conv(ap, ty_int), mknum(ty_int, 7));
    pre = mk(N_ASSIGN, ap->ty, ap, conv(arith(N_AND, ty_int, a, mknum(ty_int, -8)), ap->ty));
  }
  Node *p = assign_op(ap, N_ADD, mknum(ty_int, size), tok, 1);
  return deref(conv(comma(pre, p), ptr_to(ty)), ty);
}

static Node *builtin_call(char *name, Tok *at) {  // tok is just past '('
  Node *a, *b;
  Type *t;
  if (!strcmp(name, "va_start")) {
    a = assign();
    if (eat(',')) assign();
    need(')');
    if (!cur_va) error_at(at, "va_start in a function without '...'");
    return assign_to(a, mklvar(cur_va), at);
  }
  if (!strcmp(name, "va_end")) { a = assign(); need(')'); return mk(N_CAST, ty_void, a, 0); }
  if (!strcmp(name, "va_copy")) { a = assign(); need(','); b = assign(); need(')'); return assign_to(a, b, at); }
  if (!strcmp(name, "va_arg")) { a = assign(); need(','); t = typename_(); need(')'); return va_step(a, t); }
  if (!strcmp(name, "offsetof")) {
    t = typename_();
    need(',');
    Node *n = deref(mknum(ptr_to(t), 0), t);
    n = member(n, at);
    for (;;) {
      if (eat('.')) n = member(n, at);
      else if (eat('[')) { b = expr(); need(']'); n = deref(ptr_add(rv(n), b, 0), rv(n)->ty->base); }
      else break;
    }
    need(')');
    return conv(addr_of(n), ty_ulong);
  }
  if (!strcmp(name, "expect")) { a = assign(); need(','); assign(); need(')'); return a; }
  if (!strcmp(name, "constant_p")) { a = assign(); need(')'); return mknum(ty_int, is_const(a)); }
  if (!strcmp(name, "types_compatible_p")) { t = typename_(); need(','); Type *u = typename_(); need(')'); return mknum(ty_int, same_type(t, u)); }
  if (!strcmp(name, "inf") || !strcmp(name, "huge_val")) { need(')'); return mkflo(ty_double, 1e308 * 10); }
  if (!strcmp(name, "inff") || !strcmp(name, "huge_valf")) { need(')'); return mkflo(&T[TFLOAT], 1e308 * 10); }
  if (!strcmp(name, "nan") || !strcmp(name, "nanf")) {
    if (!is(')')) assign();
    need(')');
    double inf = 1e308 * 10;
    return mk(N_SUB, ty_double, mkflo(ty_double, inf), mkflo(ty_double, inf));
  }
  if (!strcmp(name, "memcpy") || !strcmp(name, "memset")) {
    a = conv(rv(assign()), ptr_to(ty_void)); need(',');
    b = rv(assign()); b = conv(b, name[3] == 's' ? ty_int : ptr_to(ty_void)); need(',');
    Node *c = conv(rv(assign()), ty_ulong); need(')');
    Node *n = mk(name[3] == 's' ? N_ZERO : N_COPY, ty_void, a, b);
    n->c = c;
    return n;
  }
  for (int i = 0; builtins[i].name; i++) {
    if (strcmp(builtins[i].name, name)) continue;
    int op = builtins[i].op;
    a = b = NULL;
    if (builtins[i].args > 0) a = conv(rv(assign()), &T[builtins[i].k]);
    if (builtins[i].args > 1) { need(','); b = conv(rv(assign()), &T[builtins[i].k]); }
    need(')');
    t = op == B_ALLOCA ? ptr_to(ty_void) : op == B_TRAP ? ty_void : op >= B_SQRT && op <= B_COPYSIGN ? ty_double : ty_int;
    Node *n = mk(N_BUILTIN, t, a, b);
    n->sub = op;
    return n;
  }
  error_at(at, "unknown builtin '%s'", at->id->name);
  return NULL;
}

static int is_typename(Tok *t) {
  if (t->kind != T_ID) return 0;
  switch (t->id->kw) {
  case 0: return t->id->sym && t->id->sym->kind == S_TYPEDEF;
  case K_CHAR: case K_CONST: case K_DOUBLE: case K_ENUM: case K_FLOAT: case K_INT:
  case K_LONG: case K_SHORT: case K_SIGNED: case K_STRUCT: case K_UNION:
  case K_UNSIGNED: case K_VOID: case K_VOLATILE: case K_BOOL: case K_TYPEOF:
  case K_RESTRICT: case K_ATTRIBUTE:
    return 1;
  }
  return 0;
}
static int starts_decl(Tok *t) {
  if (is_typename(t)) return 1;
  if (t->kind != T_ID) return 0;
  switch (t->id->kw) {
  case K_AUTO: case K_EXTERN: case K_INLINE: case K_REGISTER: case K_STATIC:
  case K_TYPEDEF: case K_ALIGNAS: case K_NORETURN: case K_STATIC_ASSERT: case K_EXTENSION:
    return 1;
  }
  return 0;
}

static Node *global_lit(Type *ty, Type **out);

static Node *primary(void) {
  Tok *t = tok;
  Node *n;
  if (t->kind == T_NUM) { next(); return number(t); }
  if (t->kind == T_CHR) { next(); return mknum(ty_int, parse_char(t)); }
  if (t->kind == T_STR) return string_node();
  if (eat('(')) { n = expr(); need(')'); return n; }
  if (t->kind != T_ID) error_at(t, "expected an expression before '%s'", tok_text(t));
  if (t->id->kw == K_GENERIC) {
    next(); need('(');
    Type *ct = rv(assign())->ty;
    Node *def = NULL;
    n = NULL;
    while (eat(',')) {
      Type *at = NULL;
      if (!eat_kw(K_DEFAULT)) at = typename_();
      need(':');
      Node *e = assign();
      if (!at) def = e;
      else if (!n && same_type(at, ct)) n = e;
    }
    need(')');
    if (!n) n = def;
    if (!n) error_at(t, "no _Generic case matches");
    return n;
  }
  if (t->id->kw == K_EXTENSION) { next(); return cast_expr(); }
  if (t->id->kw) error_at(t, "expected an expression before '%s'", t->id->name);
  next();
  Sym *s = t->id->sym;
  if (!s) {
    char *name = t->id->name;
    if (!strncmp(name, "__builtin_", 10) && is('(')) { next(); return builtin_call(name + 10, t); }
    if (cur_glob && (!strcmp(name, "__func__") || !strcmp(name, "__FUNCTION__"))) {
      Type *ty = array_of(ty_char, strlen(cur_glob->name) + 1);
      Glob *g = new_glob(NULL, ".func");
      g->size = ty->size; g->align = 1; g->defined = g->rodata = 1; g->data = (u8 *)cur_glob->name;
      return deref(mkgaddr(g, ty), ty);
    }
    if (!is('(')) error_at(t, "'%s' is not declared", name);
    warn_at(t, "implicit declaration of function '%s'", name);
    Type *ft = alloc(sizeof(Type));
    ft->kind = TFUNC; ft->base = ty_int; ft->oldstyle = 1; ft->align = 1; ft->complete = 1;
    s = alloc(sizeof(Sym));
    s->id = t->id; s->kind = S_GLOB; s->ty = ft;
    if (!t->id->glob) {
      Glob *g = new_glob(t->id, name);
      g->is_func = 1; g->ty = ft; g->tok = t; g->sig = -1;
      t->id->glob = g;
    }
    s->g = t->id->glob;
    return deref(mkgaddr(s->g, ft), ft);
  }
  switch (s->kind) {
  case S_ENUM: return mknum(s->ty, s->ival);
  case S_GLOB: return deref(mkgaddr(s->g, s->ty), s->ty);
  case S_VAR:
    if (is_scalar(s->ty)) return mklvar(s);
    n = mkladdr(s, 0);
    return deref(n, s->ty);
  }
  error_at(t, "unexpected type name '%s'", t->id->name);
  return NULL;
}

static Node *compound_literal(Type *ty) {
  if (!depth) return global_lit(ty, &ty);
  Sym *s = new_temp(ty);
  s->kind = S_VAR;
  Node *init = local_init(s, &ty);
  s->ty = ty;
  Node *v = is_scalar(ty) ? mklvar(s) : deref(mkladdr(s, 0), ty);
  if (is_scalar(ty)) { s->addr_taken = 1; v = deref(mkladdr(s, 0), ty); }
  // Keep it an lvalue: run the initializer while computing the address.
  return deref(comma(init, v->l), ty);
}

static Node *postfix(Node *n) {
  for (;;) {
    Tok *t = tok;
    if (t->kind != T_PUNCT) return n;
    switch (t->op) {
    case '[': {
      next();
      Node *i = rv(expr());
      need(']');
      n = rv(n);
      if (is_int(n->ty)) { Node *x = n; n = i; i = x; }
      if (!is_ptr(n->ty) || !is_int(i->ty)) error_at(t, "cannot index this value");
      n = deref(ptr_add(n, promote(i), 0), n->ty->base);
      break;
    }
    case '(': next(); n = call(n, t); break;
    case '.': next(); n = member(n, t); break;
    case P_ARROW: next(); n = member(deref_ptr(n, t), t); break;
    case P_INC: next(); n = assign_op(n, N_ADD, mknum(ty_int, 1), t, 1); break;
    case P_DEC: next(); n = assign_op(n, N_SUB, mknum(ty_int, 1), t, 1); break;
    default: return n;
    }
  }
}

static Node *unary(void) {
  Tok *t = tok;
  Node *n;
  if (t->kind == T_PUNCT) {
    switch (t->op) {
    case P_INC: next(); return assign_op(unary(), N_ADD, mknum(ty_int, 1), t, 0);
    case P_DEC: next(); return assign_op(unary(), N_SUB, mknum(ty_int, 1), t, 0);
    case '&': {
      next();
      n = cast_expr();
      if (n->op == N_BITF) error_at(t, "cannot take the address of a bit-field");
      if (!is_lval(n)) error_at(t, "cannot take the address of this value");
      return addr_of(n);
    }
    case '*': next(); return deref_ptr(cast_expr(), t);
    case '+': next(); n = promote(cast_expr()); if (!is_num(n->ty)) error_at(t, "invalid operand to '+'"); return is_lval(n) ? mk(N_CAST, n->ty, n, 0) : n;
    case '-':
      next();
      n = promote(cast_expr());
      if (!is_num(n->ty)) error_at(t, "invalid operand to '-'");
      if (n->op == N_NUM) return mknum(n->ty, (i64)(0 - (u64)n->ival));
      if (n->op == N_FNUM) return mkflo(n->ty, -n->fval);
      return mk(N_NEG, n->ty, n, 0);
    case '~':
      next();
      n = promote(cast_expr());
      if (!is_int(n->ty)) error_at(t, "invalid operand to '~'");
      if (n->op == N_NUM) return mknum(n->ty, ~n->ival);
      return mk(N_BNOT, n->ty, n, 0);
    case '!': next(); return mknot(scalar(cast_expr(), t));
    }
  } else if (t->kind == T_ID && (t->id->kw == K_SIZEOF || t->id->kw == K_ALIGNOF)) {
    int al = t->id->kw == K_ALIGNOF;
    Type *ty;
    next();
    if (is('(') && is_typename(peek())) {
      next();
      ty = typename_();
      need(')');
      if (is('{')) ty = postfix(compound_literal(ty))->ty;
    } else {
      // Nothing inside sizeof is evaluated, so it must not mark addresses.
      n = unary();
      if (n->op == N_BITF) error_at(t, "sizeof applied to a bit-field");
      ty = n->ty;
    }
    if (ty->kind == TFUNC || ty->kind == TVOID) return mknum(ty_ulong, 1);
    if (!ty->complete) error_at(t, "sizeof an incomplete type");
    return mknum(ty_ulong, al ? ty->align : ty->size);
  }
  return postfix(primary());
}

static Node *cast_expr(void) {
  Tok *t = tok;
  if (is('(') && is_typename(peek())) {
    next();
    Type *ty = typename_();
    need(')');
    if (is('{')) return postfix(compound_literal(ty));
    Node *n = rv(cast_expr());
    if (ty->kind == TSTRUCT && n->ty == ty) return n;
    if (ty->kind != TVOID && (!is_scalar(ty) || !is_scalar(n->ty))) error_at(t, "invalid cast");
    if (ty == n->ty && is_lval(n)) return mk(N_CAST, ty, n, 0);
    if (ty == n->ty) return n;
    return conv(n, ty);
  }
  return unary();
}

static struct { int op, prec, node; } binops[] = {
  {'*', 10, N_MUL}, {'/', 10, N_DIV}, {'%', 10, N_MOD}, {'+', 9, N_ADD}, {'-', 9, N_SUB},
  {P_SHL, 8, N_SHL}, {P_SHR, 8, N_SHR}, {'<', 7, N_LT}, {'>', 7, N_GT}, {P_LE, 7, N_LE},
  {P_GE, 7, N_GE}, {P_EQ, 6, N_EQ}, {P_NE, 6, N_NE}, {'&', 5, N_AND}, {'^', 4, N_XOR},
  {'|', 3, N_OR}, {P_ANDAND, 2, N_ANDAND}, {P_OROR, 1, N_OROR}, {0, 0, 0}
};
static u8 bin_prec[300], bin_node[300];

static Node *binary_rest(Node *l, int min) {
  for (;;) {
    Tok *t = tok;
    if (t->kind != T_PUNCT || t->op >= 300) return l;
    int p = bin_prec[t->op], op = bin_node[t->op];
    if (!p || p < min) return l;
    next();
    Node *r = binary_rest(cast_expr(), p + 1);
    if (op == N_ANDAND || op == N_OROR) {
      l = scalar(l, t); r = scalar(r, t);
      int lt = truth(l), rt = truth(r);
      if (lt >= 0 && l->op != N_LADDR) {
        if (op == N_ANDAND ? !lt : lt) { l = mknum(ty_int, lt); continue; }
        if (rt >= 0) { l = mknum(ty_int, rt); continue; }
        l = mknot(mknot(r));
        continue;
      }
      l = mk(op, ty_int, l, r);
    } else l = binary(op, l, r, t);
  }
}

static Node *cond_rest(Node *c) {
  if (!is('?')) return c;
  Tok *t = tok;
  next();
  c = scalar(c, t);
  Node *a, *b;
  if (is(':')) { a = c; warn_at(t, "'?:' without a middle operand evaluates its condition twice"); }
  else a = expr();
  need(':');
  b = cond_rest(binary_rest(cast_expr(), 1));
  a = rv(a); b = rv(b);
  Type *ty;
  if (a->ty->kind == TVOID || b->ty->kind == TVOID) {
    ty = ty_void;
    if (a->ty != ty) a = conv(a, ty);
    if (b->ty != ty) b = conv(b, ty);
  } else if (a->ty->kind == TSTRUCT || b->ty->kind == TSTRUCT) {
    if (a->ty != b->ty) error_at(t, "the two sides of '?:' have different types");
    ty = a->ty;
  } else {
    if (is_ptr(a->ty) || is_ptr(b->ty)) {
      if (!is_ptr(a->ty) || (is_null(a) && is_ptr(b->ty) && a->ty->base->kind == TVOID)) ty = b->ty;
      else if (!is_ptr(b->ty) || (is_null(b) && b->ty->base->kind == TVOID)) ty = a->ty;
      else ty = a->ty->base->kind == TVOID ? a->ty : b->ty->base->kind == TVOID ? b->ty : a->ty;
    } else {
      a = promote(a); b = promote(b);
      ty = common(a->ty, b->ty);
    }
    a = conv(a, ty); b = conv(b, ty);
  }
  int k = truth(c);
  if (k >= 0 && c->op != N_LADDR) return k ? (is_lval(a) ? mk(N_CAST, ty, a, 0) : a) : (is_lval(b) ? mk(N_CAST, ty, b, 0) : b);
  Node *n = mk(N_COND, ty, a, b);
  n->c = c;
  return n;
}
Node *ternary_rest(Node *l) { return cond_rest(binary_rest(l, 1)); }

static Node *assign(void) {
  Node *l = cast_expr();
  Tok *t = tok;
  if (t->kind == T_PUNCT) {
    int op;
    switch (t->op) {
    case '=': next(); return assign_to(l, assign(), t);
    case P_MULEQ: op = N_MUL; break; case P_DIVEQ: op = N_DIV; break;
    case P_MODEQ: op = N_MOD; break; case P_ADDEQ: op = N_ADD; break;
    case P_SUBEQ: op = N_SUB; break; case P_SHLEQ: op = N_SHL; break;
    case P_SHREQ: op = N_SHR; break; case P_ANDEQ: op = N_AND; break;
    case P_XOREQ: op = N_XOR; break; case P_OREQ: op = N_OR; break;
    default: return ternary_rest(l);
    }
    next();
    return assign_op(l, op, assign(), t, 0);
  }
  return l;
}
static Node *expr(void) {
  Node *n = assign();
  while (eat(',')) n = comma(rv(n), rv(assign()));
  return n;
}

// ---------------------------------------------------------------- declarations
static int attr_export, attr_aligned, attr_packed;

static void attributes(void) {
  while (is_kw(K_ATTRIBUTE)) {
    next(); need('('); need('(');
    int d = 0;
    while (d || !is(')')) {
      if (tok->kind == T_EOF) error_at(tok, "unterminated attribute");
      if (tok->kind == T_ID) {
        char *s = tok->id->name;
        if (!strcmp(s, "tabcc_export")) attr_export = 1;
        if (!strcmp(s, "packed") || !strcmp(s, "__packed__")) attr_packed = 1;
        if (!strcmp(s, "aligned") || !strcmp(s, "__aligned__")) {
          next();
          if (eat('(')) { attr_aligned = const_int(); need(')'); } else attr_aligned = 8;
          continue;
        }
      }
      if (is('(')) d++;
      if (is(')')) d--;
      next();
    }
    need(')'); need(')');
  }
}

static int align_up(int n, int a) { return (n + a - 1) & -a; }

static void layout(Type *s, int packed, Tok *at) {
  long long bits = 0;             // position in bits
  int align = 1, size = 0;
  for (Field *f = s->fields; f; f = f->next) {
    int a = packed ? 1 : f->ty->align;
    if (f->bitoff == -1) {        // marks a bit-field
      int unit = f->ty->size * 8;
      if (s->is_union) bits = 0;
      if (f->bitw == 0) { bits = (bits + unit - 1) / unit * unit; continue; }
      if (!packed && bits % unit + f->bitw > unit) bits = (bits + unit - 1) / unit * unit;
      f->off = bits / unit * f->ty->size;
      f->bitoff = bits % unit;
      if (packed && f->bitoff + f->bitw > unit) error_at(at, "packed bit-field crosses its unit");
      bits += f->bitw;
      if (f->id && a > align) align = a;
    } else {
      if (s->is_union) bits = 0;
      f->off = align_up((bits + 7) / 8, a);
      bits = ((long long)f->off + f->ty->size) * 8;
      if (a > align) align = a;
    }
    if ((bits + 7) / 8 > size) size = (bits + 7) / 8;
  }
  if (s->align > align) align = s->align;
  s->align = align;
  s->size = align_up(size, align);
  s->complete = 1;
}

static Type *struct_spec(int is_union) {
  Tok *at = tok;
  Ident *tag = NULL;
  attr_packed = attr_aligned = 0;
  attributes();
  if (tok->kind == T_ID && !tok->id->kw) { tag = tok->id; next(); }
  Type *s = NULL;
  if (tag && tag->tag && (tag->tag->depth == depth || !(is('{') || is(';')))) {
    s = tag->tag->ty;
    if (s->kind != TSTRUCT || s->is_union != is_union) error_at(at, "'%s' is a different kind of tag", tag->name);
  }
  if (!s) {
    s = alloc(sizeof(Type));
    s->kind = TSTRUCT; s->is_union = is_union; s->align = 1; s->tag = tag;
    if (tag) declare(tag, S_TAG, s);
  }
  if (!is('{')) return s;
  if (s->complete) error_at(at, "struct %s is defined twice", tag->name);
  next();
  int packed = attr_packed, aligned = attr_aligned;
  Field *tail = NULL;
  while (!is('}')) {
    int algn = 0;
    if (is_kw(K_STATIC_ASSERT)) { next(); need('('); const_int(); if (eat(',')) next(); need(')'); need(';'); continue; }
    Type *base = declspec(NULL, &algn, NULL, NULL);
    if (!base) error_at(tok, "unknown type name '%s'", tok_text(tok));
    int first = 1;
    while (!is(';')) {
      if (!first) need(',');
      first = 0;
      Field *f = alloc(sizeof(Field));
      Tok *t = tok;
      f->ty = is(':') ? base : declarator(base, &f->id);
      if (eat(':')) {
        if (!is_int(f->ty)) error_at(t, "bit-field needs an integer type");
        f->bitw = const_int();
        f->bitoff = -1;
        if (f->bitw < 0 || f->bitw > f->ty->size * 8) error_at(t, "bit-field width out of range");
        if (!f->bitw && f->id) error_at(t, "named bit-field of width zero");
      } else {
        if (f->ty->kind == TFUNC) error_at(t, "a member cannot be a function");
        if (!f->ty->complete) {
          if (f->ty->kind == TARRAY) s->flex = 1;
          else error_at(t, "member has an incomplete type");
        }
      }
      attr_aligned = 0;
      attributes();
      if (attr_aligned) algn = attr_aligned;
      if (algn > f->ty->align) { Type *c = alloc(sizeof(Type)); *c = *f->ty; c->align = algn; c->ptr = NULL; f->ty = c; }
      if (tail) tail->next = f; else s->fields = f;
      tail = f;
    }
    if (first && base->kind == TSTRUCT && (!base->tag || 1)) {   // anonymous member
      Field *f = alloc(sizeof(Field));
      f->ty = base;
      if (tail) tail->next = f; else s->fields = f;
      tail = f;
    }
    need(';');
  }
  next();
  attr_packed = packed; attr_aligned = aligned;
  attributes();
  if (attr_aligned) s->align = attr_aligned;
  layout(s, attr_packed, at);
  attr_aligned = attr_packed = 0;
  return s;
}

static Type *enum_spec(void) {
  Tok *at = tok;
  Ident *tag = NULL;
  attributes();
  if (tok->kind == T_ID && !tok->id->kw) { tag = tok->id; next(); }
  if (!is('{')) {
    if (!tag) error_at(at, "expected an enum tag");
    if (tag->tag) return tag->tag->ty;
    declare(tag, S_TAG, ty_int);
    return ty_int;
  }
  next();
  i64 v = 0;
  int neg = 0;
  while (!is('}')) {
    if (tok->kind != T_ID || tok->id->kw) error_at(tok, "expected an enumerator name");
    Ident *id = tok->id;
    next();
    if (eat('=')) v = const_int();
    if (v < 0) neg = 1;
    Sym *s = declare(id, S_ENUM, v > 0x7FFFFFFF ? ty_uint : ty_int);
    s->ival = fit(s->ty, v);
    v++;
    if (!eat(',')) break;
  }
  need('}');
  Type *e = alloc(sizeof(Type));
  *e = neg ? *ty_int : *ty_uint;  // GCC's choice of underlying type
  e->ptr = NULL;
  e->is_enum = 1;
  if (tag) declare(tag, S_TAG, e);
  return e;
}

static Type *declspec(int *storage, int *algn, int *isinline, int *isexport) {
  enum { VOID_ = 1, BOOL_ = 4, CHAR_ = 16, SHORT_ = 64, INT_ = 256, LONG_ = 1024,
         FLOAT_ = 4096, DOUBLE_ = 16384, SIGNED_ = 65536, UNSIGNED_ = 131072 };
  int c = 0;
  Type *ty = NULL;
  Tok *at = tok;
  for (;;) {
    if (tok->kind != T_ID) break;
    int k = tok->id->kw, add = 0;
    switch (k) {
    case 0:
      if (ty || c || !tok->id->sym || tok->id->sym->kind != S_TYPEDEF) goto done;
      ty = tok->id->sym->ty;
      break;
    case K_CONST: case K_VOLATILE: case K_RESTRICT: case K_AUTO: case K_REGISTER: case K_EXTENSION: case K_NORETURN: break;
    case K_INLINE: if (isinline) *isinline = 1; break;
    case K_TYPEDEF: case K_STATIC: case K_EXTERN:
      if (!storage) error_at(tok, "storage class not allowed here");
      *storage = k;
      break;
    case K_ATTRIBUTE:
      attr_export = attr_aligned = 0;
      attributes();
      if (attr_export && isexport) *isexport = 1;
      if (attr_aligned && algn) *algn = attr_aligned;
      continue;
    case K_ALIGNAS:
      next(); need('(');
      { int v; if (is_typename(tok)) v = typename_()->align; else v = const_int(); if (algn) *algn = v; }
      need(')');
      continue;
    case K_STRUCT: case K_UNION: case K_ENUM: case K_TYPEOF:
      if (ty || c) error_at(tok, "two types in one declaration");
      next();
      if (k == K_ENUM) ty = enum_spec();
      else if (k == K_TYPEOF) {
        need('(');
        ty = is_typename(tok) ? typename_() : expr()->ty;
        need(')');
      } else ty = struct_spec(k == K_UNION);
      continue;
    case K_VOID: add = VOID_; break; case K_BOOL: add = BOOL_; break;
    case K_CHAR: add = CHAR_; break; case K_SHORT: add = SHORT_; break;
    case K_INT: add = INT_; break; case K_LONG: add = LONG_; break;
    case K_FLOAT: add = FLOAT_; break; case K_DOUBLE: add = DOUBLE_; break;
    case K_SIGNED: add = SIGNED_; break; case K_UNSIGNED: add = UNSIGNED_; break;
    default: goto done;
    }
    if (add) { if (ty) error_at(tok, "two types in one declaration"); c += add; }
    next();
  }
done:
  if (ty) return ty;
  switch (c) {
  case 0: return NULL;
  case VOID_: return ty_void;
  case BOOL_: return &T[TBOOL];
  case CHAR_: return ty_char;
  case SIGNED_ + CHAR_: return &T[TSCHAR];
  case UNSIGNED_ + CHAR_: return &T[TUCHAR];
  case SHORT_: case SHORT_ + INT_: case SIGNED_ + SHORT_: case SIGNED_ + SHORT_ + INT_: return &T[TSHORT];
  case UNSIGNED_ + SHORT_: case UNSIGNED_ + SHORT_ + INT_: return &T[TUSHORT];
  case INT_: case SIGNED_: case SIGNED_ + INT_: return ty_int;
  case UNSIGNED_: case UNSIGNED_ + INT_: return ty_uint;
  case LONG_: case LONG_ + INT_: case SIGNED_ + LONG_: case SIGNED_ + LONG_ + INT_: return &T[TLONG];
  case UNSIGNED_ + LONG_: case UNSIGNED_ + LONG_ + INT_: return ty_ulong;
  case LONG_ * 2: case LONG_ * 2 + INT_: case SIGNED_ + LONG_ * 2: case SIGNED_ + LONG_ * 2 + INT_: return ty_llong;
  case UNSIGNED_ + LONG_ * 2: case UNSIGNED_ + LONG_ * 2 + INT_: return &T[TULLONG];
  case FLOAT_: return &T[TFLOAT];
  case DOUBLE_: return ty_double;
  case DOUBLE_ + LONG_: return &T[TLDOUBLE];
  }
  error_at(at, "invalid combination of type words");
  return NULL;
}

static Type *declspec_int(int *st, int *al, int *inl, int *ex, Tok *at) {
  Type *t = declspec(st, al, inl, ex);
  if (!t) t = ty_int;             // implicit int
  return t;
}

static void skip_quals(void) {
  while (is_kw(K_CONST) || is_kw(K_VOLATILE) || is_kw(K_RESTRICT)) next();
  attributes();
}

static Type *func_params(void) {  // tok is just past '('
  Type *f = alloc(sizeof(Type));
  int cap = 0, cap2 = 0;
  f->kind = TFUNC; f->align = 1; f->complete = 1;
  if (eat(')')) { f->oldstyle = 1; return f; }
  if (tok->kind == T_ID && !tok->id->kw && !is_typename(tok)) {   // K&R names
    f->oldstyle = 1;
    for (;;) {
      if (tok->kind != T_ID || tok->id->kw) error_at(tok, "expected a parameter name");
      f->pnames = grow(f->pnames, &cap2, f->nparams + 1, sizeof(Ident *));
      f->pnames[f->nparams++] = tok->id;
      next();
      if (!eat(',')) break;
    }
    need(')');
    return f;
  }
  for (;;) {
    if (eat(P_ELL)) { f->variadic = 1; break; }
    int st = 0;
    Tok *at = tok;
    if (!starts_decl(tok)) error_at(tok, "expected a parameter type before '%s'", tok_text(tok));
    Type *t = declspec_int(&st, NULL, NULL, NULL, at);
    Ident *id = NULL;
    t = declarator(t, &id);
    attributes();
    if (t->kind == TVOID) {
      if (!f->nparams && !id && is(')')) break;
      error_at(at, "a parameter cannot be void");
    }
    if (t->kind == TARRAY) t = ptr_to(t->base);
    else if (t->kind == TFUNC) t = ptr_to(t);
    f->params = grow(f->params, &cap, f->nparams + 1, sizeof(Type *));
    f->pnames = grow(f->pnames, &cap2, f->nparams + 1, sizeof(Ident *));
    f->params[f->nparams] = t;
    f->pnames[f->nparams++] = id;
    if (!eat(',')) break;
  }
  need(')');
  return f;
}

// A declarator is a list of type derivations, applied from the base outwards.
static Deriv *deriv_list(Ident **name) {
  Deriv *head = NULL, *tail = NULL;
  for (;;) {
    if (eat('*')) {
      Deriv *d = alloc(sizeof(Deriv));
      d->kind = TPTR;
      if (tail) tail->next = d; else head = d;
      tail = d;
      skip_quals();
    } else if (is_kw(K_ATTRIBUTE) || is_kw(K_CONST) || is_kw(K_VOLATILE) || is_kw(K_RESTRICT)) skip_quals();
    else break;
  }
  Deriv *inner = NULL, *suf = NULL;
  if (is('(')) {
    Tok *p = peek();
    int fn = (p->kind == T_PUNCT && p->op == ')') || (starts_decl(p) && p->id->kw != K_ATTRIBUTE);
    if (!fn) { next(); inner = deriv_list(name); need(')'); }
  } else if (tok->kind == T_ID && !tok->id->kw) {
    if (!name) error_at(tok, "unexpected name '%s'", tok->id->name);
    *name = tok->id;
    next();
  }
  for (;;) {
    Deriv *d;
    if (eat('[')) {
      d = alloc(sizeof(Deriv));
      d->kind = TARRAY;
      while (is_kw(K_STATIC) || is_kw(K_CONST) || is_kw(K_RESTRICT) || is_kw(K_VOLATILE)) next();
      if (is('*') && peek()->kind == T_PUNCT && peek()->op == ']') next();
      if (is(']')) d->len = -1;
      else {
        Tok *t = tok;
        Node *n = ternary_rest(cast_expr());
        if (n->op != N_NUM) error_at(t, "variable-length arrays are not supported");
        if (n->ival < 0) error_at(t, "array size is negative");
        d->len = n->ival;
      }
      need(']');
    } else if (eat('(')) {
      d = alloc(sizeof(Deriv));
      d->kind = TFUNC;
      d->t = func_params();
    } else break;
    d->next = suf;                // suffixes apply right to left
    suf = d;
  }
  if (suf) {
    if (tail) tail->next = suf; else head = suf;
    for (tail = suf; tail->next; tail = tail->next) ;
  }
  if (inner) { if (tail) tail->next = inner; else head = inner; }
  return head;
}

static Type *declarator(Type *base, Ident **name) {
  Tok *at = tok;
  Deriv *d = deriv_list(name);
  if (is_kw(K_ASM)) { next(); need('('); while (!is(')')) next(); next(); }
  for (; d; d = d->next) {
    if (d->kind == TPTR) base = ptr_to(base);
    else if (d->kind == TARRAY) {
      if (!base->complete || base->kind == TFUNC) error_at(at, "array of an incomplete type");
      base = array_of(base, d->len);
    } else {
      if (base->kind == TARRAY || base->kind == TFUNC) error_at(at, "a function cannot return an array or function");
      d->t->base = base;
      base = d->t;
    }
  }
  return base;
}

static Type *typename_(void) {
  Tok *at = tok;
  Type *t = declspec(NULL, NULL, NULL, NULL);
  if (!t) error_at(at, "expected a type name before '%s'", tok_text(tok));
  return declarator(t, NULL);
}

// ---------------------------------------------------------------- initializers
typedef struct Init { struct Init *next; int off; Type *ty; Field *f; Node *e; Tok *tok; } Init;
static Init *ihead, *itail;
static Node *pend; static Tok *pend_tok;  // an expression read ahead of its place

static void add_init(int off, Type *ty, Field *f, Node *e, Tok *t) {
  Init *i = alloc(sizeof(Init));
  i->off = off; i->ty = ty; i->f = f; i->e = e; i->tok = t;
  if (itail) itail->next = i; else ihead = i;
  itail = i;
}

static void init_obj(Type *ty, int off, Field *f, int *flexlen);

static int init_string(Type *ty, int off, int *flexlen) {
  Type *b = ty->base;
  Tok *t = tok;
  int wide = t->s[0] == 'L' || t->s[0] == 'U' || (t->s[0] == 'u' && t->s[1] != '8');
  if (!is_int(b) || (wide ? b->size < 2 : b->size != 1)) return 0;
  Type *st = string_lit();
  int n = st->len;
  if (ty->len < 0) *flexlen = n;
  else if (n > ty->len) n = ty->len;
  // Stored as one blob: a constant array the back ends copy whole.
  Glob *g = new_glob(NULL, ".init");
  g->size = n * b->size; g->align = b->align; g->defined = g->rodata = 1;
  g->data = alloc(g->size + 1);
  memcpy(g->data, strbuf.p, g->size);
  Type *at = array_of(b, n);
  add_init(off, at, NULL, deref(mkgaddr(g, at), at), t);
  return 1;
}

static void designated(Type *ty, int off, Field *f, int *flexlen) {
  // More designators, or '=' and the value.
  if (is('[')) {
    if (ty->kind != TARRAY) error_at(tok, "'[' designator for something that is not an array");
    next();
    i64 i = const_int();
    need(']');
    if (i < 0 || (ty->len >= 0 && i >= ty->len)) error_at(tok, "array designator out of range");
    designated(ty->base, off + i * ty->base->size, NULL, NULL);
  } else if (is('.')) {
    next();
    int o;
    if (ty->kind != TSTRUCT || tok->kind != T_ID) error_at(tok, "bad member designator");
    Field *g = find_field(ty, tok->id, &o);
    if (!g) error_at(tok, "no member named '%s'", tok->id->name);
    next();
    designated(g->ty, off + o, g, NULL);
  } else {
    eat('=');
    init_obj(ty, off, f, flexlen);
  }
}

static int more_init(int braced, int full) {  // after an element
  if (braced) { if (!eat(',')) return 0; return !is('}'); }
  if (full || !is(',')) return 0;
  Tok *p = peek();
  if (p->kind == T_PUNCT && (p->op == '}' || p->op == '.' || p->op == '[')) return 0;
  next();
  return 1;
}

static void init_list(Type *ty, int off, int braced, int *flexlen) {
  if (braced && is('}')) { if (ty->kind == TARRAY && ty->len < 0) *flexlen = 0; return; }
  if (ty->kind == TARRAY) {
    int i = 0, max = 0, len = ty->len, es = ty->base->size;
    do {
      if (braced && is('[')) {
        Tok *t = tok;
        next();
        i = const_int();
        int hi = i;
        if (eat(P_ELL)) hi = const_int();
        need(']');
        if (i < 0 || hi < i || (len >= 0 && hi >= len)) error_at(t, "array designator out of range");
        Init *mark = itail;
        designated(ty->base, off + i * es, NULL, NULL);
        Init *from = mark ? mark->next : ihead, *end = itail;
        for (int k = i + 1; k <= hi; k++)
          for (Init *x = from; x; x = x->next) { add_init(x->off + (k - i) * es, x->ty, x->f, x->e, x->tok); if (x == end) break; }
        i = hi;
      } else if (len >= 0 && i >= len) {
        warn_at(tok, "too many initializers");
        assign();
      } else init_obj(ty->base, off + i * es, NULL, NULL);
      if (++i > max) max = i;
    } while (more_init(braced, len >= 0 && i >= len));
    if (len < 0) *flexlen = max;
    return;
  }
  Field *f = ty->fields;
  for (;;) {
    while (f && f->bitoff && !f->id && f->ty->kind != TSTRUCT) f = f->next;
    while (f && !f->id && f->ty->kind != TSTRUCT) f = f->next;
    if (braced && is('.')) {
      next();
      if (tok->kind != T_ID) error_at(tok, "expected a member name");
      Ident *id = tok->id;
      int o;
      Field *g = find_field(ty, id, &o);
      if (!g) error_at(tok, "no member named '%s'", id->name);
      next();
      designated(g->ty, off + o, g, NULL);
      for (f = ty->fields; f; f = f->next) {  // continue after the top-level member
        if (f == g) break;
        int oo;
        if (!f->id && f->ty->kind == TSTRUCT && find_field(f->ty, id, &oo)) break;
      }
    } else if (!f) {
      if (!ty->fields) { if (!braced) return; }
      warn_at(tok, "too many initializers");
      assign();
    } else {
      int fl = -1;
      init_obj(f->ty, off + f->off, f, &fl);
      if (fl >= 0 && f->ty->kind == TARRAY && f->ty->len < 0 && flexlen) *flexlen = fl * f->ty->base->size;
    }
    if (f) f = ty->is_union ? NULL : f->next;
    Field *g = f;
    while (g && !g->id && g->ty->kind != TSTRUCT) g = g->next;
    if (!more_init(braced, !g)) return;
  }
}

static void init_obj(Type *ty, int off, Field *f, int *flexlen) {
  Tok *t = tok;
  if (ty->kind == TARRAY || ty->kind == TSTRUCT) {
    if (!pend && is('{')) {
      next();
      if (ty->kind == TARRAY && tok->kind == T_STR && is_int(ty->base) && init_string(ty, off, flexlen)) eat(',');
      else init_list(ty, off, 1, flexlen);
      need('}');
      return;
    }
    if (!pend && ty->kind == TARRAY && tok->kind == T_STR && init_string(ty, off, flexlen)) return;
    if (!pend && tok->kind != T_STR) { pend_tok = t; pend = assign(); }
    if (pend && ty->kind == TSTRUCT && pend->ty == ty) { Node *e = pend; pend = NULL; add_init(off, ty, NULL, e, pend_tok); return; }
    if (pend && ty->kind == TARRAY && pend->ty->kind == TARRAY && same_type(pend->ty, ty)) {  // from a compound literal
      if (ty->len < 0) *flexlen = pend->ty->len;
      Node *e = pend; pend = NULL; add_init(off, e->ty, NULL, e, pend_tok); return;
    }
    init_list(ty, off, 0, flexlen);
    return;
  }
  if (!pend && eat('{')) {
    if (is('}')) add_init(off, ty, f, mknum(ty_int, 0), t);
    else init_obj(ty, off, f, NULL);
    eat(',');
    need('}');
    return;
  }
  Node *e = pend ? pend : assign();
  if (pend) t = pend_tok;
  pend = NULL;
  e = rv(e);
  if (!is_scalar(e->ty)) error_at(t, "this initializer has the wrong type");
  add_init(off, ty, f, conv(e, ty), t);
}

static int init_extra;            // bytes a flexible array member needs past the type

static Init *parse_init(Type **pty) {
  Init *sh = ihead, *st = itail, *r;
  Node *sp = pend;
  int fl = -1;
  Type *ty = *pty;
  ihead = itail = NULL; pend = NULL;
  init_obj(ty, 0, NULL, &fl);
  if (ty->kind == TARRAY && ty->len < 0) *pty = array_of(ty->base, fl < 0 ? 0 : fl);
  init_extra = ty->kind == TSTRUCT && ty->flex && fl > 0 ? align_up(fl, ty->align) : 0;
  r = ihead;
  ihead = sh; itail = st; pend = sp;
  return r;
}

static void put_bytes(u8 *p, u64 v, int n) { for (int i = 0; i < n; i++) p[i] = v >> (i * 8); }

static int const_init(Init *i) {  // can this item live in static data?
  Node *e = i->e;
  if (i->ty->kind == TARRAY || i->ty->kind == TSTRUCT) return e->op == N_DEREF && e->l->op == N_GADDR && (e->l->g->rodata || !strcmp(e->l->g->name, ".lit"));
  return is_const(e) || (e->op == N_GADDR && e->ty->size == 4);
}

static void clear_rel(Glob *g, int off, int size) {
  for (int i = 0; i < g->nrel; i++)
    if (g->rel[i].off >= off && g->rel[i].off < off + size) { g->rel[i] = g->rel[--g->nrel]; i--; }
}

static void write_init(Glob *g, Init *i) {
  for (; i; i = i->next) {
    Node *e = i->e;
    if (!const_init(i)) error_at(i->tok, "this initializer is not a constant");
    if (!g->data) {
      if (is_const(e) && e->op == N_NUM && !e->ival) continue;
      g->data = alloc(g->size + 8);
    }
    u8 *p = g->data + i->off;
    if (i->ty->kind == TARRAY || i->ty->kind == TSTRUCT) {
      Glob *s = e->l->g;
      int n = i->ty->size;
      if (g->nrel) clear_rel(g, i->off, n);
      if (s->data) memcpy(p, s->data + e->l->ival, n); else memset(p, 0, n);
      for (int k = 0; k < s->nrel; k++)
        if (s->rel[k].off >= e->l->ival && s->rel[k].off < e->l->ival + n)
          add_reloc(g, s->rel[k].off - e->l->ival + i->off, R_ADDR, s->rel[k].g, s->rel[k].add, 0);
      continue;
    }
    if (i->f && i->f->bitw) {
      u64 old = 0, mask = i->f->bitw == 64 ? ~0ull : (1ull << i->f->bitw) - 1;
      int n = i->ty->size;
      for (int k = 0; k < n; k++) old |= (u64)p[k] << (k * 8);
      if (e->op != N_NUM) error_at(i->tok, "this initializer is not a constant");
      old = (old & ~(mask << i->f->bitoff)) | ((u64)e->ival & mask) << i->f->bitoff;
      put_bytes(p, old, n);
      continue;
    }
    if (g->nrel && i->off <= g->rel[g->nrel - 1].off) clear_rel(g, i->off, i->ty->size);
    if (e->op == N_GADDR) { put_bytes(p, 0, 4); add_reloc(g, i->off, R_ADDR, e->g, e->ival, 0); }
    else if (e->op == N_NUM) put_bytes(p, e->ival, i->ty->size);
    else if (i->ty->kind == TFLOAT) { float v = e->fval; memcpy(p, &v, 4); }
    else memcpy(p, &e->fval, 8);
  }
}

static Node *global_lit(Type *ty, Type **out) {
  Init *i = parse_init(&ty);
  Glob *g = new_glob(NULL, ".lit");
  g->size = ty->size; g->align = ty->align; g->defined = 1; g->is_static = 1;
  write_init(g, i);
  *out = ty;
  return deref(mkgaddr(g, ty), ty);
}

static Node *zero_node(Node *addr, int size) {
  Node *n = mk(N_ZERO, ty_void, addr, mknum(ty_int, 0));
  n->c = mknum(ty_ulong, size);
  return n;
}
static Node *copy_node(Node *dst, Node *src, int size) {
  Node *n = mk(N_COPY, ty_void, dst, src);
  n->c = mknum(ty_ulong, size);
  return n;
}

static Node *local_init(Sym *s, Type **pty) {
  Type *ty = *pty;
  if (is_scalar(ty)) {
    int brace = eat('{');
    Tok *t = tok;
    Node *e = assign();
    if (brace) { eat(','); need('}'); }
    return assign_to(mklvar(s), e, t);
  }
  Init *list = parse_init(pty), *i;
  ty = *pty;
  s->ty = ty;
  int n = 0, all = 1;
  for (i = list; i; i = i->next) { n++; if (!const_init(i)) all = 0; }
  if (list && !list->next && list->off == 0 && list->ty == ty && ty->kind == TSTRUCT)
    return assign_to(deref(mkladdr(s, 0), ty), list->e, list->tok);
  if (all && n > 2) {             // copy from a constant image
    Glob *g = new_glob(NULL, ".init");
    g->size = ty->size; g->align = ty->align; g->defined = g->rodata = 1;
    write_init(g, list);
    if (g->data) return copy_node(mkladdr(s, 0), mkgaddr(g, ty), ty->size);
    return zero_node(mkladdr(s, 0), ty->size);
  }
  Node *r = zero_node(mkladdr(s, 0), ty->size);
  for (i = list; i; i = i->next) {
    Node *a = conv(mkladdr(s, i->off), ptr_to(i->ty)), *st;
    if (i->ty->kind == TARRAY) st = copy_node(a, rv(i->e), i->ty->size);
    else {
      Node *l = deref(a, i->ty);
      if (i->f && i->f->bitw) { l = mk(N_BITF, i->ty, a, 0); l->f = i->f; }
      st = assign_to(l, i->e, i->tok);
    }
    r = comma(r, st);
  }
  return r;
}

// ---------------------------------------------------------------- blocks
Block *new_block(void) {
  Block *b = alloc(sizeof(Block));
  b->next = blocks;
  blocks = b;
  nblocks++;
  return b;
}
static void emit(Node *n) {
  if (!n || is_const(n)) return;
  if (n->next) { Node *c = mk(0, 0, 0, 0); *c = *n; n = c; }
  n->next = NULL;
  if (blk->last) blk->last->next = n; else blk->first = n;
  blk->last = n;
}
static void jump(Block *to) { if (!blk->term) { blk->term = J_JMP; blk->t = to; } }
static void start(Block *b) { jump(b); blk = b; }
static void branch(Node *c, Block *t, Block *f) {
  int k = truth(c);
  if (k >= 0) { jump(k ? t : f); return; }
  if (c->op == N_NOT) { branch(c->l, f, t); return; }
  if (c->op == N_ANDAND || c->op == N_OROR) {
    Block *m = new_block();
    if (c->op == N_ANDAND) branch(c->l, m, f); else branch(c->l, t, m);
    blk = m;
    branch(c->r, t, f);
    return;
  }
  if (c->op == N_COMMA) { emit(c->l); branch(c->r, t, f); return; }
  if (blk->term) return;
  blk->term = J_BR; blk->cond = c; blk->t = t; blk->f = f;
}

// ---------------------------------------------------------------- switch
static int cmp_case(const void *a, const void *b) {
  const Case *x = a, *y = b;
  if (cur_switch->ty->uns) return (u64)x->lo < (u64)y->lo ? -1 : (u64)x->lo > (u64)y->lo;
  return x->lo < y->lo ? -1 : x->lo > y->lo;
}
typedef struct { int from, to; } Cluster;

static void switch_leaf(Switch *s, Sym *v, Cluster *c) {
  Node *x = mklvar(v);
  Case *k = s->c + c->from;
  if (c->from == c->to) {
    if (k->lo == k->hi) { branch(binary(N_EQ, x, mknum(s->ty, k->lo), tok), k->b, s->def); return; }
    Type *u = s->ty->size == 8 ? &T[TULLONG] : ty_uint;
    Node *d = conv(arith(N_SUB, s->ty, x, mknum(s->ty, k->lo)), u);
    branch(arith(N_LE, ty_int, d, mknum(u, k->hi - k->lo)), k->b, s->def);
    return;
  }
  i64 lo = k->lo, hi = s->c[c->to].hi;
  int n = hi - lo + 1;
  Node *d = arith(N_SUB, s->ty, x, mknum(s->ty, lo));
  if (s->ty->size == 8) {
    Block *in = new_block();
    branch(arith(N_LT, ty_int, conv(d, &T[TULLONG]), mknum(&T[TULLONG], n)), in, s->def);
    blk = in;
    d = conv(d, ty_int);
  }
  Block **tab = alloc(n * sizeof(Block *));
  for (int i = c->from; i <= c->to; i++)
    for (i64 j = s->c[i].lo; j <= s->c[i].hi; j++) tab[j - lo] = s->c[i].b;
  for (int i = 0; i < n; i++) if (!tab[i]) tab[i] = s->def;
  if (blk->term) return;
  blk->term = J_SWITCH; blk->cond = d; blk->tab = tab; blk->ntab = n; blk->f = s->def;
}
static void switch_tree(Switch *s, Sym *v, Cluster *c, int lo, int hi) {
  if (lo == hi) { switch_leaf(s, v, c + lo); return; }
  int mid = (lo + hi + 1) / 2;
  Block *a = new_block(), *b = new_block();
  branch(binary(N_LT, mklvar(v), mknum(s->ty, s->c[c[mid].from].lo), tok), a, b);
  blk = a; switch_tree(s, v, c, lo, mid - 1);
  blk = b; switch_tree(s, v, c, mid, hi);
}

static void switch_stmt(Tok *at) {
  need('(');
  Node *e = promote(expr());
  if (!is_int(e->ty)) error_at(at, "switch needs an integer");
  need(')');
  Switch s;
  memset(&s, 0, sizeof s);
  s.ty = e->ty; s.up = cur_switch;
  Sym *v = new_temp(e->ty);
  emit(mk(N_ASSIGN, e->ty, mklvar(v), e));
  Block *head = blk, *end = new_block(), *sb = brk;
  blk = new_block();              // code before the first case is unreachable
  cur_switch = &s; brk = end;
  statement();
  jump(end);
  if (!s.def) s.def = end;
  qsort(s.c, s.n, sizeof(Case), cmp_case);
  cur_switch = s.up; brk = sb;
  for (int i = 1; i < s.n; i++)
    if (s.ty->uns ? (u64)s.c[i].lo <= (u64)s.c[i - 1].hi : s.c[i].lo <= s.c[i - 1].hi) error_at(at, "duplicate case value %lld", s.c[i].lo);
  blk = head;
  if (!s.n) jump(s.def);
  else {
    Cluster *c = alloc(s.n * sizeof(Cluster));
    int n = 0;
    for (int i = 0; i < s.n;) {   // group dense runs into jump tables
      int j = i, best = i;
      while (j + 1 < s.n) {
        u64 span = (u64)s.c[j + 1].hi - (u64)s.c[i].lo + 1;
        if (span > 4096 || span > (u64)(j + 2 - i) * 5 + 4) break;
        best = ++j;
      }
      if (best - i < 3) best = i;
      c[n].from = i; c[n++].to = best;
      i = best + 1;
    }
    switch_tree(&s, v, c, 0, n - 1);
  }
  blk = end;
}

// ---------------------------------------------------------------- statements
static void local_decl(void);

static Label *find_label(Ident *id) {
  Label *l;
  for (l = labels; l; l = l->next) if (l->id == id) return l;
  l = alloc(sizeof(Label));
  l->id = id; l->b = new_block(); l->next = labels; l->tok = tok;
  return labels = l;
}
static void compound(void) {
  Sym *mark = scope;
  depth++;
  while (!is('}')) {
    if (tok->kind == T_EOF) error_at(tok, "missing '}' at end of file");
    if (starts_decl(tok)) {
      Tok *p = peek();
      if (!(p->kind == T_PUNCT && p->op == ':')) { local_decl(); continue; }
    }
    statement();
  }
  next();
  leave_scope(mark);
  depth--;
}
static Node *paren_cond(void) {
  Tok *t = tok;
  need('(');
  Node *n = scalar(expr(), t);
  need(')');
  return n;
}
static void loop_body(Block *b, Block *c) {
  Block *sb = brk, *sc = cont;
  brk = b; cont = c;
  statement();
  brk = sb; cont = sc;
}

static void statement(void) {
  Tok *t = tok;
  if (eat('{')) { compound(); return; }
  if (eat(';')) return;
  if (t->kind == T_ID) {
    Block *a, *b, *c, *d;
    if (!t->id->kw) {
      Tok *p = peek();
      if (p->kind == T_PUNCT && p->op == ':') {
        next(); next();
        Label *l = find_label(t->id);
        if (l->defined) error_at(t, "label '%s' is defined twice", t->id->name);
        l->defined = 1;
        start(l->b);
        attributes();
        if (is('}')) return;
        if (starts_decl(tok) && !(peek()->kind == T_PUNCT && peek()->op == ':')) { local_decl(); return; }
        statement();
        return;
      }
    }
    switch (t->id->kw) {
    case K_IF: {
      next();
      Node *e = paren_cond();
      a = new_block(); b = new_block();
      branch(e, a, b);
      blk = a;
      statement();
      if (eat_kw(K_ELSE)) {
        c = new_block();
        jump(c);
        blk = b;
        statement();
        start(c);
      } else start(b);
      return;
    }
    case K_WHILE:
      next();
      a = new_block(); b = new_block(); c = new_block();
      start(a);
      branch(paren_cond(), b, c);
      blk = b;
      loop_body(c, a);
      jump(a);
      blk = c;
      return;
    case K_DO:
      next();
      a = new_block(); b = new_block(); c = new_block();
      start(a);
      loop_body(c, b);
      start(b);
      if (!eat_kw(K_WHILE)) error_at(tok, "expected 'while' after the body of 'do'");
      branch(paren_cond(), a, c);
      need(';');
      blk = c;
      return;
    case K_FOR: {
      Node *inc = NULL;
      Sym *mark = scope;
      next();
      need('(');
      depth++;
      if (starts_decl(tok)) local_decl();
      else if (!eat(';')) { emit(expr()); need(';'); }
      a = new_block(); b = new_block(); c = new_block(); d = new_block();
      start(a);
      if (!is(';')) { Tok *ct = tok; branch(scalar(expr(), ct), b, d); }
      else jump(b);
      need(';');
      if (!is(')')) inc = expr();
      need(')');
      blk = b;
      loop_body(d, c);
      start(c);
      emit(inc);
      jump(a);
      blk = d;
      leave_scope(mark);
      depth--;
      return;
    }
    case K_SWITCH: next(); switch_stmt(t); return;
    case K_CASE: case K_DEFAULT: {
      if (!cur_switch) error_at(t, "'%s' outside a switch", t->id->name);
      Switch *s = cur_switch;
      a = new_block();
      next();
      if (t->id->kw == K_CASE) {
        i64 lo = fit(s->ty, const_int()), hi = lo;
        if (eat(P_ELL)) hi = fit(s->ty, const_int());
        s->c = grow(s->c, &s->cap, s->n + 1, sizeof(Case));
        s->c[s->n].lo = lo; s->c[s->n].hi = hi; s->c[s->n++].b = a;
      } else {
        if (s->def) error_at(t, "two default labels in one switch");
        s->def = a;
      }
      need(':');
      start(a);
      if (is('}')) return;
      if (starts_decl(tok)) { local_decl(); return; }
      statement();
      return;
    }
    case K_BREAK:
      next(); need(';');
      if (!brk) error_at(t, "'break' outside a loop or switch");
      jump(brk);
      blk = new_block();
      return;
    case K_CONTINUE:
      next(); need(';');
      if (!cont) error_at(t, "'continue' outside a loop");
      jump(cont);
      blk = new_block();
      return;
    case K_GOTO:
      next();
      if (tok->kind != T_ID) error_at(tok, "expected a label name");
      jump(find_label(tok->id)->b);
      next(); need(';');
      blk = new_block();
      return;
    case K_RETURN: {
      Node *e = NULL;
      Type *rt = cur_fty->base;
      next();
      if (!is(';')) {
        e = rv(expr());
        if (rt->kind == TVOID) { emit(e); e = NULL; }
        else if (rt->kind == TSTRUCT) {
          if (e->ty != rt) error_at(t, "returned value has the wrong type");
          emit(copy_node(mklvar(cur_sret), addr_of(e), rt->size));
          e = NULL;
        } else {
          if (!is_scalar(e->ty)) error_at(t, "returned value has the wrong type");
          e = conv(e, rt);
        }
      }
      need(';');
      if (!blk->term) { blk->term = J_RET; blk->cond = e; }
      blk = new_block();
      return;
    }
    case K_ASM: error_at(t, "inline assembly is not supported");
    }
  }
  Node *e = expr();
  if (!is(';')) error_at(tok, "expected ';' before '%s'", tok_text(tok));
  next();
  emit(e);
}

// ---------------------------------------------------------------- file scope
static Glob *declare_global(Ident *id, Type *ty, int st, int inl, Tok *at) {
  Glob *g = id->glob;
  Sym *old = id->sym;
  while (old && old->depth) old = old->prev;
  int stat = st == K_STATIC || (ty->kind == TFUNC && !st && old && old->kind == S_GLOB && old->g->is_static) ||
             (st == K_EXTERN && old && old->kind == S_GLOB && old->g->is_static);
  if (stat) {
    g = old && old->kind == S_GLOB && old->g->is_static ? old->g : NULL;
    if (!g) { g = new_glob(id, id->name); g->is_static = 1; g->sig = -1; }
  } else if (!g) {
    g = new_glob(id, id->name);
    g->sig = -1;
    id->glob = g;
  }
  if (old && old->kind == S_GLOB && !old->depth) {
    if (old->ty->kind != ty->kind) error_at(at, "'%s' was declared as something else", id->name);
    if (ty->kind == TARRAY && ty->len < 0) ty = old->ty;
    if (ty->kind == TFUNC && ty->oldstyle && !ty->nparams && !old->ty->oldstyle) ty = old->ty;
  } else if (old && !old->depth && !depth) error_at(at, "'%s' was declared as something else", id->name);
  if (g->ty && !g->is_static && (g->ty->kind == TFUNC) != (ty->kind == TFUNC)) error_at(at, "'%s' is a function in one place and a variable in another", id->name);
  g->is_func = ty->kind == TFUNC;
  if (!g->tok) g->tok = at;
  if (!g->defined || (g->ty->kind == TARRAY && g->ty->len < 0)) g->ty = ty;
  if (inl) g->weak = 1;
  if (old && old->kind == S_GLOB && old->depth == depth && old->g == g) old->ty = ty;
  else { Sym *s = declare(id, S_GLOB, ty); s->g = g; }
  return g;
}

static void define_data(Glob *g, Type *ty, int algn, Init *init, int has_init, Tok *at) {
  if (!ty->complete) {
    if (ty->kind == TARRAY && ty->len < 0) ty = array_of(ty->base, 1);
    else error_at(at, "'%s' has an incomplete type", g->name);
  }
  if (g->defined && has_init && g->weak != 2) error_at(at, "'%s' is defined twice", g->name);
  if (g->defined && !has_init && g->size >= ty->size) return;   // tentative again
  g->ty = ty; g->size = ty->size + (has_init ? init_extra : 0); g->align = algn > ty->align ? algn : ty->align;
  if (g->align < 4 && g->size >= 4) g->align = 4;
  // Like GCC on x86, align big objects to 32. Old programs lean on the padding:
  // DOOM's sprite name table has no terminator and relies on a zero after it.
  if (g->size >= 32 && g->align < 32) g->align = 32;
  g->defined = 1;
  g->weak = has_init ? 0 : 2;     // 2: a tentative definition
  if (has_init) write_init(g, init);
}

static void function(Glob *g, Type *fty, Tok *at) {
  Sym *mark = scope;
  if (g->defined) {
    if (!g->weak) error_at(at, "'%s' is defined twice", g->name);
    g = new_glob(NULL, g->name);  // another copy of an inline function
    g->is_func = g->is_static = 1;
  }
  g->defined = 1; g->ty = fty;
  blocks = NULL; nblocks = 0; labels = NULL;
  brk = cont = NULL; cur_switch = NULL; cur_sret = cur_va = NULL;
  cur_fty = fty; cur_glob = g;
  Block *entry = blk = new_block();
  depth = 1;
  int narrow = 0;
  if (fty->oldstyle && fty->nparams) {  // K&R parameter declarations
    fty->params = alloc(fty->nparams * sizeof(Type *));
    while (!is('{')) {
      Tok *t = tok;
      Type *base = declspec(NULL, NULL, NULL, NULL);
      if (!base) error_at(t, "expected a parameter declaration");
      do {
        Ident *id = NULL;
        Type *ty = declarator(base, &id);
        if (ty->kind == TARRAY) ty = ptr_to(ty->base);
        if (ty->kind == TFUNC) ty = ptr_to(ty);
        int i = 0;
        while (i < fty->nparams && fty->pnames[i] != id) i++;
        if (i == fty->nparams) error_at(t, "'%s' is not a parameter", id ? id->name : "?");
        fty->params[i] = ty;
      } while (eat(','));
      need(';');
    }
    for (int i = 0; i < fty->nparams; i++) if (!fty->params[i]) fty->params[i] = ty_int;
    narrow = 1;
  }
  need('{');
  if (fty->base->kind != TVOID && !fty->base->complete) error_at(at, "function returns an incomplete type");
  g->sig = func_sig(fty);
  Sym **ps = alloc((fty->nparams + 1) * sizeof(Sym *));
  if (fty->base->kind == TSTRUCT) cur_sret = new_temp(ptr_to(fty->base));
  if (fty->variadic) cur_va = new_temp(ptr_to(ty_char));
  for (int i = 0; i < fty->nparams; i++) {
    if (!fty->params[i]->complete) error_at(at, "parameter %d has an incomplete type", i + 1);
    ps[i] = declare(fty->pnames[i], S_VAR, fty->params[i]);
    if (narrow && is_small(fty->params[i])) {
      Node *a = mk(N_CAST, ty_int, mklvar(ps[i]), 0);
      emit(mk(N_ASSIGN, ps[i]->ty, mklvar(ps[i]), mk(N_CAST, ps[i]->ty, a, 0)));
    }
  }
  compound();
  if (!blk->term) { blk->term = J_RET; blk->cond = NULL; }
  for (Label *l = labels; l; l = l->next) if (!l->defined) error_at(l->tok, "label '%s' is not defined", l->id->name);
  gen_function(g, fty, ps, fty->nparams, cur_sret, cur_va, entry, blocks, nblocks);
  leave_scope(mark);
  depth = 0;
  cur_glob = NULL;
  stat_funcs++;
}

static void static_assert_(void) {
  Tok *t = tok;
  next(); need('(');
  i64 v = const_int();
  char *msg = "";
  if (eat(',')) { msg = tok_text(tok); while (tok->kind == T_STR) next(); }
  need(')'); need(';');
  if (!v) error_at(t, "static assertion failed %s", msg);
}

static void local_decl(void) {
  int st = 0, al = 0;
  if (is_kw(K_STATIC_ASSERT)) { static_assert_(); return; }
  Tok *at = tok;
  Type *base = declspec_int(&st, &al, NULL, NULL, at);
  if (eat(';')) return;
  do {
    Ident *id = NULL;
    Tok *t = tok;
    Type *ty = declarator(base, &id);
    attributes();
    if (!id) error_at(t, "expected a name before '%s'", tok_text(tok));
    if (st == K_TYPEDEF) { declare(id, S_TYPEDEF, ty); continue; }
    if (ty->kind == TFUNC || st == K_EXTERN) { declare_global(id, ty, K_EXTERN, 0, t); continue; }
    if (ty->kind == TVOID) error_at(t, "variable '%s' is void", id->name);
    if (id->sym && id->sym->depth == depth) error_at(t, "'%s' is declared twice", id->name);
    if (st == K_STATIC) {
      char *name = alloc(strlen(cur_glob->name) + id->len + 2);
      sprintf(name, "%s.%s", cur_glob->name, id->name);
      Glob *g = new_glob(id, name);
      g->is_static = 1;
      g->ty = ty;
      Sym *s = declare(id, S_GLOB, ty);
      s->g = g;
      Init *in = NULL;
      int has = eat('=');
      if (has) in = parse_init(&ty);
      s->ty = ty;
      define_data(g, ty, al, in, has, t);
      continue;
    }
    Sym *s = declare(id, S_VAR, ty);
    if (eat('=')) {
      Node *n = local_init(s, &ty);
      s->ty = ty;
      emit(n);
    }
    if (!ty->complete) error_at(t, "'%s' has an incomplete type", id->name);
  } while (eat(','));
  if (!is(';')) error_at(tok, "expected ';' before '%s'", tok_text(tok));
  next();
}

static void external_decl(void) {
  int st = 0, al = 0, inl = 0, ex = 0;
  if (eat(';')) return;
  if (is_kw(K_STATIC_ASSERT)) { static_assert_(); return; }
  if (is_kw(K_ASM)) error_at(tok, "inline assembly is not supported");
  Tok *at = tok;
  if (tok->kind != T_ID) error_at(tok, "expected a declaration before '%s'", tok_text(tok));
  if (!starts_decl(tok) && !(peek()->kind == T_PUNCT && peek()->op == '(')) {
    if (peek()->kind == T_ID) error_at(tok, "unknown type name '%s'", tok->id->name);
  }
  Type *base = declspec_int(&st, &al, &inl, &ex, at);
  if (eat(';')) return;
  for (int first = 1;; first = 0) {
    Ident *id = NULL;
    Tok *t = tok;
    Type *ty = declarator(base, &id);
    attr_export = attr_aligned = 0;
    attributes();
    if (attr_export) ex = 1;
    if (attr_aligned) al = attr_aligned;
    if (!id) error_at(t, "expected a name before '%s'", tok_text(tok));
    if (st == K_TYPEDEF) {
      if (id->sym && id->sym->depth == 0 && !same_type(id->sym->ty, ty)) error_at(t, "'%s' is declared twice with different types", id->name);
      declare(id, S_TYPEDEF, ty);
    } else {
      Glob *g = declare_global(id, ty, st, inl, t);
      if (ex) g->exported = 1;
      if (ty->kind == TFUNC) {
        if (first && (is('{') || (ty->oldstyle && ty->nparams && !is(';') && !is(',')))) { function(g, ty, t); return; }
      } else {
        if (ty->kind == TVOID) error_at(t, "variable '%s' is void", id->name);
        if (eat('=')) {
          Init *in = parse_init(&ty);
          Sym *s = id->sym;
          s->ty = ty;
          define_data(g, ty, al, in, 1, t);
        } else if (st != K_EXTERN) {
          ty = id->sym->ty;
          if (ty->complete || !(ty->kind == TARRAY)) {
            if (ty->kind == TSTRUCT && !ty->complete) { g->size = -1; }
            else define_data(g, ty, al, NULL, 0, t);
          } else if (!g->defined) { define_data(g, ty, al, NULL, 0, t); }
        }
      }
    }
    if (!eat(',')) break;
  }
  if (!is(';')) error_at(tok, "expected ';' before '%s'", tok_text(tok));
  next();
}

void parse_unit(void) {
  static int ready;
  if (!ready) {
    ready = 1;
    init_types();
    for (int i = 0; binops[i].prec; i++) { bin_prec[binops[i].op] = binops[i].prec; bin_node[binops[i].op] = binops[i].node; }
  }
  ahead = NULL;
  depth = 0;
  scope = NULL;
  next();
  while (tok->kind != T_EOF) external_decl();
  leave_scope(NULL);
}
