// The preprocessor: Dave Prosser's algorithm over linked token lists.
#include "tabcc.h"
#include <time.h>

struct Hide { Hide *next; Macro *m; };
struct Macro {
  Ident *id;
  Tok *body;
  Ident **params; int nparams;
  int func, variadic;
  int builtin;      // 1 __FILE__, 2 __LINE__, 3 __COUNTER__, 4 __DATE__, 5 __TIME__
};

typedef struct Cond { struct Cond *next; int taken, active, had_else; Tok *tok; } Cond;
typedef struct Inc { struct Inc *next; Tok *cur; Cond *conds; } Inc;

static Tok *cur;            // next raw token
static Inc *incs;
static Cond *conds;
static int isolated, inc_depth, counter;
static char *incdirs[64]; static int nincdirs;
static Ident *id_defined, *id_va_args, *id_once, *id_has_include;

void pp_add_include(const char *dir) {
  if (nincdirs == 64) fatal("too many include directories");
  incdirs[nincdirs++] = save(dir, strlen(dir));
}

static int hidden(Hide *h, Macro *m) {
  for (; h; h = h->next) if (h->m == m) return 1;
  return 0;
}
static Hide *hide_add(Hide *h, Macro *m) {
  if (hidden(h, m)) return h;
  Hide *n = alloc(sizeof(Hide));
  n->next = h;
  n->m = m;
  return n;
}
static Hide *hide_union(Hide *a, Hide *b) {
  if (!a) return b;
  for (; b; b = b->next) a = hide_add(a, b->m);
  return a;
}
static Hide *hide_inter(Hide *a, Hide *b) {
  Hide *r = NULL;
  for (; a; a = a->next) if (hidden(b, a->m)) r = hide_add(r, a->m);
  return r;
}

static Tok *copy_tok(Tok *t) {
  Tok *n = alloc(sizeof(Tok));
  *n = *t;
  return n;
}

static Tok *text_tok(char *s, Tok *at) {  // tokenize a scrap of text
  File *f = alloc(sizeof(File));
  f->path = at ? at->file->path : "<built-in>";
  f->text = s;
  int keep = stat_lines;
  Tok *t = tokenize(f);
  stat_lines = keep;
  for (Tok *u = t; u; u = u->next) {
    if (at) { u->file = at->file; u->line = at->line; }
    u->bol = 0;
  }
  return t;
}

static Tok *cut_eof(Tok *t) {   // drop the trailing T_EOF of a scrap
  if (t->kind == T_EOF) return NULL;
  Tok *u = t;
  while (u->next && u->next->kind != T_EOF) u = u->next;
  u->next = NULL;
  return t;
}

static Tok *str_tok(char *s, int n, Tok *at) {
  char *b = alloc(n * 2 + 3), *w = b;
  *w++ = '"';
  for (int i = 0; i < n; i++) { if (s[i] == '"' || s[i] == '\\') *w++ = '\\'; *w++ = s[i]; }
  *w++ = '"';
  Tok *t = copy_tok(at);
  t->kind = T_STR; t->s = b; t->len = w - b; t->id = NULL;
  return t;
}

static Tok *stringize(Tok *arg, Tok *at) {
  int n = 0;
  Tok *t;
  for (t = arg; t; t = t->next) n += t->len + 1;
  char *b = alloc(n * 2 + 3), *w = b;
  *w++ = '"';
  for (t = arg; t; t = t->next) {
    if (t != arg && (t->sp || t->bol)) *w++ = ' ';
    for (int i = 0; i < t->len; i++) {
      char c = t->s[i];
      if ((t->kind == T_STR || t->kind == T_CHR) && (c == '"' || c == '\\')) *w++ = '\\';
      *w++ = c;
    }
  }
  *w++ = '"';
  t = copy_tok(at);
  t->kind = T_STR; t->s = b; t->len = w - b; t->id = NULL;
  return t;
}

static Tok *paste(Tok *a, Tok *b) {
  char *s = alloc(a->len + b->len + 1);
  memcpy(s, a->s, a->len);
  memcpy(s + a->len, b->s, b->len);
  Tok *t = text_tok(s, a);
  if (t->kind == T_EOF || (t->next && t->next->kind != T_EOF)) error_at(a, "pasting \"%s\" does not give a valid token", s);
  t->next = NULL;
  t->sp = a->sp; t->bol = a->bol;
  t->hide = hide_inter(a->hide, b->hide);
  return t;
}

static Tok *expand_list(Tok *list) {  // fully macro-expand a separate list
  Tok *save_cur = cur, head, *tail = &head, *t;
  head.next = NULL;
  cur = list;
  isolated++;
  while ((t = pp_next())) { tail = tail->next = copy_tok(t); tail->next = NULL; }
  isolated--;
  cur = save_cur;
  return head.next;
}

static void directive(void);

static Tok *raw_next(void) {      // for collecting macro arguments
  for (;;) {
    if (!cur || cur->kind == T_EOF) return NULL;
    if (cur->bol && cur->kind == T_PUNCT && cur->op == '#' && !isolated) { directive(); continue; }
    Tok *t = cur;
    cur = cur->next;
    return t;
  }
}

static int expand(Tok *t) {       // cur == t; returns 1 when replaced
  Macro *m = t->id->macro;
  if (!m || t->noexp) return 0;
  if (hidden(t->hide, m)) { return 0; }
  Tok *rest = t->next;
  if (m->builtin) {
    Tok *n;
    char b[32];
    switch (m->builtin) {
    case 1: n = str_tok(t->file->path, strlen(t->file->path), t); break;
    case 4: n = str_tok("Dec 10 1993", 11, t); break;
    case 5: n = str_tok("00:00:00", 8, t); break;
    default:
      sprintf(b, "%d", m->builtin == 2 ? t->line : counter++);
      n = copy_tok(t);
      n->kind = T_NUM; n->id = NULL; n->s = save(b, strlen(b)); n->len = strlen(b);
    }
    n->next = rest;
    cur = n;
    return 1;
  }
  Tok **args = NULL, **exps = NULL;
  Hide *hs = t->hide;
  int nargs = 0;
  if (m->func) {
    // Directives between the name and '(' are rare; look past newlines only.
    if (!rest || rest->kind != T_PUNCT || rest->op != '(') return 0;
    cur = rest->next;
    int cap = m->nparams + 1, depth = 0;
    args = alloc(cap * sizeof(Tok *));
    exps = alloc(cap * sizeof(Tok *));
    Tok head, *tail = &head, *u;
    head.next = NULL;
    for (;;) {
      u = raw_next();
      if (!u) error_at(t, "unterminated call of macro \"%s\"", m->id->name);
      if (u->kind == T_PUNCT) {
        if (u->op == '(') depth++;
        else if (u->op == ')') { if (!depth--) break; }
        else if (u->op == ',' && !depth && !(m->variadic && nargs == m->nparams - 1)) {
          if (nargs < cap) args[nargs] = head.next;
          nargs++;
          tail = &head;
          head.next = NULL;
          continue;
        }
      }
      tail = tail->next = copy_tok(u);
      tail->next = NULL;
    }
    if (nargs < cap) args[nargs] = head.next;
    nargs++;
    if (nargs == 1 && !args[0] && !m->nparams) nargs = 0;
    if (nargs > m->nparams || (nargs < m->nparams && !(m->variadic && nargs == m->nparams - 1)))
      error_at(t, "macro \"%s\" needs %d arguments, got %d", m->id->name, m->nparams, nargs);
    hs = hide_inter(hs, u->hide);
    rest = cur;
  }
  hs = hide_add(hs, m);

  Tok head, *tail = &head, *b;
  head.next = NULL;
  int pasting = 0;
  for (b = m->body; b; b = b->next) {
    if (b->kind == T_PUNCT && b->op == P_PASTE && b->noexp && tail != &head) { pasting = 1; continue; }
    Tok *ins = NULL;              // tokens this body element turns into
    int p = -1, is_arg = 0;
    if (m->func && b->kind == T_ID)
      for (int i = 0; i < m->nparams; i++) if (m->params[i] == b->id) p = i;
    if (m->func && b->kind == T_PUNCT && b->op == '#' && b->next && b->next->kind == T_ID) {
      int q = -1;
      for (int i = 0; i < m->nparams; i++) if (m->params[i] == b->next->id) q = i;
      if (q >= 0) { ins = stringize(args[q], b); ins->next = NULL; ins->sp = b->sp; b = b->next; is_arg = 2; }
    }
    if (p >= 0) {
      is_arg = 1;
      int next_paste = b->next && b->next->kind == T_PUNCT && b->next->op == P_PASTE;
      if (pasting || next_paste) {
        ins = args[p];
        // GNU ", ## __VA_ARGS__": drop the comma when the arguments are empty.
        if (pasting && !ins && m->variadic && p == m->nparams - 1 && tail->kind == T_PUNCT && tail->op == ',') {
          Tok *q = &head;
          while (q->next != tail) q = q->next;
          q->next = NULL; tail = q; pasting = 0;
          continue;
        }
        if (pasting && m->variadic && p == m->nparams - 1 && tail->kind == T_PUNCT && tail->op == ',') pasting = 0;
      } else {
        if (args[p] && !exps[p]) exps[p] = expand_list(args[p]);
        ins = exps[p];
      }
    }
    if (!is_arg) { ins = copy_tok(b); ins->next = NULL; }
    if (pasting) {
      pasting = 0;
      if (!ins) continue;
      if (tail->op != -99) {      // -99 marks an empty left operand
        Tok *j = paste(tail, ins), *q = &head;
        while (q->next != tail) q = q->next;
        q->next = j; tail = j;
        ins = ins->next;
      } else {
        Tok *q = &head;
        while (q->next != tail) q = q->next;
        q->next = NULL; tail = q;
      }
    } else if (!ins && b->next && b->next->kind == T_PUNCT && b->next->op == P_PASTE) {
      tail = tail->next = copy_tok(b);
      tail->next = NULL; tail->op = -99; tail->kind = T_PUNCT; tail->len = 0;
      continue;
    }
    for (Tok *u = ins; u; u = u->next) {
      tail = tail->next = copy_tok(u);
      if (u == ins && is_arg) tail->sp = b->sp;
      tail->next = NULL;
    }
  }
  if (tail != &head && tail->op == -99) {
    Tok *q = &head;
    while (q->next != tail) q = q->next;
    q->next = NULL; tail = q;
  }
  for (Tok *u = head.next; u; u = u->next) {
    if (u->op == -99) { u->s = ""; }
    u->hide = hide_union(u->hide, hs);
    u->line = t->line;
    u->file = t->file;
    u->bol = 0;
  }
  if (head.next) { head.next->sp = t->sp; head.next->bol = 0; }
  // Remove leftover placemarkers.
  for (Tok *q = &head; q->next;) {
    if (q->next->op == -99) { if (q->next == tail) tail = q; q->next = q->next->next; }
    else q = q->next;
  }
  tail->next = rest;
  cur = head.next ? head.next : rest;
  return 1;
}

// ---------------------------------------------------------------- #if
typedef struct { i64 v; int u; } PV;
static Tok *ex;             // expression cursor
static Tok *ex_at;

static int ex_is(int op) { return ex && ex->kind == T_PUNCT && ex->op == op; }
static PV pp_cond(int live);

i64 parse_char(Tok *t);
static PV pp_prim(int live) {
  PV r = {0, 0};
  if (!ex) error_at(ex_at, "#if expression ends early");
  Tok *t = ex;
  if (t->kind == T_PUNCT) {
    ex = ex->next;
    switch (t->op) {
    case '(': r = pp_cond(live); if (!ex_is(')')) error_at(ex_at, "expected ')' in #if"); ex = ex->next; return r;
    case '!': r = pp_prim(live); r.v = !r.v; r.u = 0; return r;
    case '~': r = pp_prim(live); r.v = ~r.v; return r;
    case '-': r = pp_prim(live); r.v = (i64)(0 - (u64)r.v); return r;
    case '+': return pp_prim(live);
    }
    error_at(t, "unexpected '%s' in #if", tok_text(t));
  }
  ex = ex->next;
  if (t->kind == T_NUM) {
    char *e, *s = tok_text(t);
    if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) r.v = strtoull(s + 2, &e, 2);
    else r.v = (i64)strtoull(s, &e, 0);
    for (; *e; e++) {
      if (*e == 'u' || *e == 'U') r.u = 1;
      else if (*e != 'l' && *e != 'L') error_at(t, "bad integer '%s' in #if", s);
    }
    if (r.v < 0) r.u = 1;
  } else if (t->kind == T_CHR) r.v = parse_char(t);
  else if (t->kind != T_ID) error_at(t, "unexpected '%s' in #if", tok_text(t));
  return r;
}
static int pp_prec(void) {
  if (!ex || ex->kind != T_PUNCT) return 0;
  switch (ex->op) {
  case '*': case '/': case '%': return 10;
  case '+': case '-': return 9;
  case P_SHL: case P_SHR: return 8;
  case '<': case '>': case P_LE: case P_GE: return 7;
  case P_EQ: case P_NE: return 6;
  case '&': return 5;
  case '^': return 4;
  case '|': return 3;
  case P_ANDAND: return 2;
  case P_OROR: return 1;
  }
  return 0;
}
static PV pp_bin(int min, int live) {
  PV a = pp_prim(live);
  int p;
  while ((p = pp_prec()) >= min && p) {
    int op = ex->op;
    ex = ex->next;
    int rl = live;
    if (op == P_ANDAND) rl = live && a.v;
    if (op == P_OROR) rl = live && !a.v;
    PV b = pp_bin(p + 1, rl);
    int u = a.u | b.u;
    PV r = {0, 0};
    r.u = u;
    switch (op) {
    case '*': r.v = (i64)((u64)a.v * (u64)b.v); break;
    case '/': case '%':
      if (!b.v) { if (live) error_at(ex_at, "division by zero in #if"); break; }
      if (op == '/') r.v = u ? (i64)((u64)a.v / (u64)b.v) : a.v / b.v;
      else r.v = u ? (i64)((u64)a.v % (u64)b.v) : a.v % b.v;
      break;
    case '+': r.v = (i64)((u64)a.v + (u64)b.v); break;
    case '-': r.v = (i64)((u64)a.v - (u64)b.v); break;
    case P_SHL: r.v = (i64)((u64)a.v << (b.v & 63)); r.u = a.u; break;
    case P_SHR: r.v = a.u ? (i64)((u64)a.v >> (b.v & 63)) : a.v >> (b.v & 63); r.u = a.u; break;
    case '<': r.v = u ? (u64)a.v < (u64)b.v : a.v < b.v; r.u = 0; break;
    case '>': r.v = u ? (u64)a.v > (u64)b.v : a.v > b.v; r.u = 0; break;
    case P_LE: r.v = u ? (u64)a.v <= (u64)b.v : a.v <= b.v; r.u = 0; break;
    case P_GE: r.v = u ? (u64)a.v >= (u64)b.v : a.v >= b.v; r.u = 0; break;
    case P_EQ: r.v = a.v == b.v; r.u = 0; break;
    case P_NE: r.v = a.v != b.v; r.u = 0; break;
    case '&': r.v = a.v & b.v; break;
    case '^': r.v = a.v ^ b.v; break;
    case '|': r.v = a.v | b.v; break;
    case P_ANDAND: r.v = a.v && b.v; r.u = 0; break;
    case P_OROR: r.v = a.v || b.v; r.u = 0; break;
    }
    a = r;
  }
  return a;
}
static PV pp_cond(int live) {
  PV c = pp_bin(1, live);
  if (ex_is('?')) {
    ex = ex->next;
    PV a = pp_cond(live && c.v);
    if (!ex_is(':')) error_at(ex_at, "expected ':' in #if");
    ex = ex->next;
    PV b = pp_cond(live && !c.v);
    PV r = c.v ? a : b;
    r.u = a.u | b.u;
    return r;
  }
  return c;
}

static Tok *take_line(void) {     // detach the rest of the directive line
  Tok head, *tail = &head;
  head.next = NULL;
  while (cur && !cur->bol && cur->kind != T_EOF) {
    tail = tail->next = copy_tok(cur);
    tail->next = NULL;
    cur = cur->next;
  }
  return head.next;
}
static void skip_line(void) { while (cur && !cur->bol && cur->kind != T_EOF) cur = cur->next; }

static File *find_include(char *name, int quoted, File *from) {
  char path[1024];
  File *f;
  if (name[0] == '/') return open_file(name);
  if (quoted) {
    char *slash = strrchr(from->path, '/');
    int n = slash ? slash - from->path + 1 : 0;
    if (n + strlen(name) >= sizeof path) return NULL;
    memcpy(path, from->path, n);
    strcpy(path + n, name);
    if ((f = open_file(path))) return f;
  }
  for (int i = 0; i < nincdirs; i++) {
    if (strlen(incdirs[i]) + strlen(name) + 2 > sizeof path) continue;
    sprintf(path, "%s/%s", incdirs[i], name);
    if ((f = open_file(path))) return f;
  }
  return NULL;
}

static char *include_name(Tok *l, int *quoted, Tok *at) {
  if (l && l->kind == T_STR) { *quoted = 1; return save(l->s + 1, l->len - 2); }
  if (l && l->kind == T_PUNCT && l->op == '<') {
    Buf b = {0, 0, 0};
    for (l = l->next; l && !(l->kind == T_PUNCT && l->op == '>'); l = l->next) {
      if (l->sp && b.n) b_byte(&b, ' ');
      b_bytes(&b, l->s, l->len);
    }
    b_byte(&b, 0);
    *quoted = 0;
    return (char *)b.p;
  }
  error_at(at, "expected a file name after #include");
  return NULL;
}

static int eval_if(Tok *at) {
  Tok *line = take_line(), *t;
  for (t = line; t; t = t->next) {
    if (t->kind != T_ID || (t->id != id_defined && t->id != id_has_include)) continue;
    int v = 0;
    Tok *n = t->next, *end;
    if (t->id == id_defined) {
      int paren = n && n->kind == T_PUNCT && n->op == '(';
      if (paren) n = n->next;
      if (!n || n->kind != T_ID) error_at(at, "expected a name after defined");
      v = n->id->macro != NULL;
      end = n->next;
      if (paren) { if (!end) error_at(at, "expected ')' after defined"); end = end->next; }
    } else {
      int q;
      if (!n) error_at(at, "bad __has_include");
      char *name = include_name(n->next, &q, at);
      v = find_include(name, q, at->file) != NULL;
      for (end = n; end && !(end->kind == T_PUNCT && end->op == ')'); end = end->next) ;
      if (end) end = end->next;
    }
    t->kind = T_NUM; t->id = NULL; t->s = v ? "1" : "0"; t->len = 1;
    t->next = end;
  }
  ex = expand_list(line);
  ex_at = at;
  if (!ex) error_at(at, "#if with no expression");
  PV r = pp_cond(1);
  if (ex) error_at(at, "extra tokens after #if expression");
  return r.v != 0;
}

static Ident *directive_name(Tok *h) {
  Tok *t = h->next;
  return t && !t->bol && t->kind == T_ID ? t->id : NULL;
}

// Skip a false group. Leaves cur at the '#' that ends it.
static void skip_group(void) {
  int depth = 0;
  for (; cur->kind != T_EOF; cur = cur->next) {
    if (!cur->bol || cur->kind != T_PUNCT || cur->op != '#') continue;
    Ident *d = directive_name(cur);
    if (!d) continue;
    if (!strcmp(d->name, "if") || !strcmp(d->name, "ifdef") || !strcmp(d->name, "ifndef")) depth++;
    else if (!strcmp(d->name, "endif")) { if (!depth--) return; }
    else if (!depth && (!strcmp(d->name, "else") || !strcmp(d->name, "elif"))) return;
  }
}

static void push_cond(int taken, Tok *at) {
  Cond *c = alloc(sizeof(Cond));
  c->next = conds; c->taken = taken; c->tok = at;
  conds = c;
  if (!taken) skip_group();
}

static void define(Tok *l, Tok *at) {
  if (!l || l->kind != T_ID) error_at(at, "expected a macro name");
  Macro *m = alloc(sizeof(Macro));
  m->id = l->id;
  Tok *t = l->next;
  if (t && t->kind == T_PUNCT && t->op == '(' && !t->sp) {
    int cap = 0;
    m->func = 1;
    t = t->next;
    while (t && !(t->kind == T_PUNCT && t->op == ')')) {
      Ident *p = NULL;
      if (t->kind == T_ID) {
        p = t->id;
        if (t->next && t->next->kind == T_PUNCT && t->next->op == P_ELL) { m->variadic = 1; t = t->next; }
      } else if (t->kind == T_PUNCT && t->op == P_ELL) { m->variadic = 1; p = id_va_args; }
      else error_at(at, "bad macro parameter list");
      m->params = grow(m->params, &cap, m->nparams + 1, sizeof(Ident *));
      m->params[m->nparams++] = p;
      t = t->next;
      if (t && t->kind == T_PUNCT && t->op == ',') t = t->next;
      else if (!t || t->op != ')') error_at(at, "bad macro parameter list");
    }
    if (!t) error_at(at, "bad macro parameter list");
    t = t->next;
  }
  m->body = t;
  for (; t; t = t->next) if (t->kind == T_PUNCT && t->op == P_PASTE) t->noexp = 1;
  l->id->macro = m;
}

static void directive(void) {
  Tok *hash = cur;
  cur = cur->next;
  if (!cur || cur->bol) return;   // null directive
  Tok *t = cur;
  if (t->kind == T_NUM) { skip_line(); return; }  // "# 12 file" markers
  if (t->kind != T_ID) error_at(t, "bad preprocessor directive");
  char *d = t->id->name;
  cur = cur->next;
  if (!strcmp(d, "define")) { define(take_line(), t); return; }
  if (!strcmp(d, "undef")) { Tok *l = take_line(); if (l && l->id) l->id->macro = NULL; return; }
  if (!strcmp(d, "include") || !strcmp(d, "include_next")) {
    Tok *l = take_line();
    int q;
    if (l && l->kind == T_ID) l = expand_list(l);
    char *name = include_name(l, &q, t);
    File *f = find_include(name, q, t->file);
    if (!f) error_at(t, "cannot find include file \"%s\"", name);
    if (f->once) return;
    if (++inc_depth > 100) error_at(t, "#include nested too deeply");
    Inc *i = alloc(sizeof(Inc));
    i->next = incs; i->cur = cur; i->conds = conds;
    incs = i;
    conds = NULL;
    cur = tokenize(f);
    return;
  }
  if (!strcmp(d, "ifdef") || !strcmp(d, "ifndef")) {
    Tok *l = take_line();
    if (!l || l->kind != T_ID) error_at(t, "expected a name after #%s", d);
    push_cond((l->id->macro != NULL) == (d[2] == 'd'), t);
    return;
  }
  if (!strcmp(d, "if")) { int v = eval_if(t); push_cond(v, t); return; }
  if (!strcmp(d, "elif") || !strcmp(d, "else")) {
    if (!conds) error_at(t, "#%s without #if", d);
    if (conds->had_else) error_at(t, "#%s after #else", d);
    if (d[2] == 's') {
      conds->had_else = 1;
      skip_line();
      if (conds->taken) skip_group(); else conds->taken = 1;
    } else if (conds->taken) { skip_line(); skip_group(); }
    else if (eval_if(t)) conds->taken = 1;
    else skip_group();
    return;
  }
  if (!strcmp(d, "endif")) {
    if (!conds) error_at(t, "#endif without #if");
    conds = conds->next;
    skip_line();
    return;
  }
  if (!strcmp(d, "pragma")) { if (cur->kind == T_ID && !cur->bol && cur->id == id_once) hash->file->once = 1; skip_line(); return; }
  if (!strcmp(d, "error")) {
    Tok *l = take_line();
    error_at(t, "#error %s", l ? tok_text(stringize(l, l)) : "");
  }
  if (!strcmp(d, "line")) {
    Tok *l = expand_list(take_line());
    if (!l || l->kind != T_NUM) error_at(t, "#line needs a number");
    int delta = atoi(tok_text(l)) - (t->line + 1);
    for (Tok *u = cur; u; u = u->next) u->line += delta;
    return;
  }
  if (!strcmp(d, "warning") || !strcmp(d, "ident")) { skip_line(); return; }
  error_at(t, "unknown directive #%s", d);
}

Tok *pp_next(void) {
  for (;;) {
    Tok *t = cur;
    if (!t) return NULL;          // end of an isolated list
    if (t->kind == T_EOF) {
      if (conds) error_at(conds->tok, "unterminated #if");
      if (!incs) return t;
      cur = incs->cur; conds = incs->conds;
      incs = incs->next;
      inc_depth--;
      continue;
    }
    if (t->bol && t->kind == T_PUNCT && t->op == '#' && !isolated) { directive(); continue; }
    if (t->kind == T_ID && t->id->macro) {
      if (expand(t)) continue;
      if (hidden(t->hide, t->id->macro) && !t->noexp) {
        Tok *n = copy_tok(t);     // painted blue: never expands again
        n->noexp = 1;
        cur = t->next;
        return n;
      }
    }
    cur = t->next;
    return t;
  }
}

static Macro **predefs; static int npredefs, cpredefs;

void pp_define(const char *name, const char *body) {
  char *s = alloc(strlen(name) + strlen(body) + 2);
  sprintf(s, "%s %s", name, body);
  Tok *t = cut_eof(text_tok(s, NULL));
  define(t, t);
  predefs = grow(predefs, &cpredefs, npredefs + 1, sizeof(Macro *));
  predefs[npredefs++] = t->id->macro;
}
void pp_undef(const char *name) {
  Ident *id = intern0(name);
  id->macro = NULL;
  for (int i = 0; i < npredefs; i++) if (predefs[i]->id == id) { predefs[i] = predefs[--npredefs]; i--; }
}

static void builtin(const char *name, int n) {
  Macro *m = alloc(sizeof(Macro));
  m->id = intern0(name);
  m->builtin = n;
  m->id->macro = m;
  predefs = grow(predefs, &cpredefs, npredefs + 1, sizeof(Macro *));
  predefs[npredefs++] = m;
}

void pp_init(void) {
  id_defined = intern0("defined");
  id_va_args = intern0("__VA_ARGS__");
  id_once = intern0("once");
  id_has_include = intern0("__has_include");
  builtin("__FILE__", 1);
  builtin("__LINE__", 2);
  builtin("__COUNTER__", 3);
  builtin("__DATE__", 4);
  builtin("__TIME__", 5);
  static char *defs[] = {
    "__STDC__", "1", "__STDC_VERSION__", "199901L", "__STDC_HOSTED__", "1",
    "__STDC_NO_ATOMICS__", "1", "__STDC_NO_THREADS__", "1", "__STDC_NO_VLA__", "1",
    "__STDC_NO_COMPLEX__", "1",
    "__tabcc__", "1", "__wasm__", "1", "__wasm32__", "1", "__ILP32__", "1",
    "__CHAR_BIT__", "8", "__INT_MAX__", "2147483647", "__SIZEOF_INT__", "4",
    "__SIZEOF_LONG__", "4", "__SIZEOF_POINTER__", "4", "__SIZEOF_LONG_LONG__", "8",
    "__SIZEOF_SIZE_T__", "4", "__SIZE_TYPE__", "unsigned long", "__PTRDIFF_TYPE__", "long",
    "__ORDER_LITTLE_ENDIAN__", "1234", "__ORDER_BIG_ENDIAN__", "4321",
    "__BYTE_ORDER__", "1234", "__FLT_EVAL_METHOD__", "0", NULL };
  for (int i = 0; defs[i]; i += 2) pp_define(defs[i], defs[i + 1]);
}

// Macros do not survive from one translation unit to the next.


void pp_start(File *f) {
  pp_reset_macros();
  for (int i = 0; i < npredefs; i++) predefs[i]->id->macro = predefs[i];
  incs = NULL; conds = NULL; inc_depth = 0; isolated = 0;
  cur = tokenize(f);
}
