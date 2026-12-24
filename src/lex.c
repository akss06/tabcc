// Memory, buffers, diagnostics, identifiers and the tokenizer.
#include "tabcc.h"

static char *arena, *arena_end;

void *alloc(int size) {
  size = (size + 7) & ~7;
  if (arena_end - arena < size) {
    int chunk = size > (1 << 20) ? size : (1 << 20);
    arena = calloc(1, chunk);
    if (!arena) fatal("out of memory");
    arena_end = arena + chunk;
  }
  void *p = arena;
  arena += size;
  return p;
}

void *grow(void *p, int *cap, int need, int elem) {
  if (need <= *cap) return p;
  int n = *cap ? *cap * 2 : 16;
  while (n < need) n *= 2;
  *cap = n;
  p = realloc(p, (size_t)n * elem);
  if (!p) fatal("out of memory");
  return p;
}

char *save(const char *s, int n) {
  char *p = alloc(n + 1);
  if (n) memcpy(p, s, n);
  return p;
}

void fatal(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "tabcc: error: ");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  exit(1);
}

static void report(Tok *t, const char *kind, const char *fmt, va_list ap) {
  if (t && t->file) fprintf(stderr, "%s:%d: ", t->file->path, t->line);
  fprintf(stderr, "%s: ", kind);
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  if (!t || !t->file || !t->file->text) return;
  // Show the source line, with a caret when the token came straight from it.
  char *text = t->file->text, *p = text;
  int line = 1;
  while (*p && line < t->line) if (*p++ == '\n') line++;
  char *e = p;
  while (*e && *e != '\n') e++;
  fprintf(stderr, "  %.*s\n", (int)(e - p), p);
  if (t->s >= p && t->s < e) {
    fprintf(stderr, "  ");
    for (; p < t->s; p++) fputc(*p == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^\n");
  }
}

void error_at(Tok *t, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  report(t, "error", fmt, ap);
  va_end(ap);
  exit(1);
}

int quiet;
void warn_at(Tok *t, const char *fmt, ...) {
  va_list ap;
  if (quiet) return;
  va_start(ap, fmt);
  report(t, "warning", fmt, ap);
  va_end(ap);
}

// ---------------------------------------------------------------- buffers
void b_byte(Buf *b, int c) {
  if (b->n == b->cap) b->p = grow(b->p, &b->cap, b->n + 1, 1);
  b->p[b->n++] = c;
}
void b_bytes(Buf *b, const void *p, int n) {
  if (n <= 0) return;
  b->p = grow(b->p, &b->cap, b->n + n, 1);
  memcpy(b->p + b->n, p, n);
  b->n += n;
}
void b_u32(Buf *b, u32 v) {
  while (v >= 128) { b_byte(b, (v & 127) | 128); v >>= 7; }
  b_byte(b, v);
}
void b_i64(Buf *b, i64 v) {
  for (;;) {
    int c = v & 127;
    v >>= 7;
    if ((v == 0 && !(c & 64)) || (v == -1 && (c & 64))) { b_byte(b, c); return; }
    b_byte(b, c | 128);
  }
}
void b_str(Buf *b, const char *s, int n) { b_u32(b, n); b_bytes(b, s, n); }

// ---------------------------------------------------------------- identifiers
#define HSIZE 16384
static Ident *htab[HSIZE];

static Ident *intern_h(const char *s, int n, u32 h) {
  Ident *i;
  for (i = htab[h & (HSIZE - 1)]; i; i = i->hnext)
    if (i->hash == h && i->len == n && !memcmp(i->name, s, n)) return i;
  i = alloc(sizeof(Ident));
  i->name = save(s, n);
  i->len = n;
  i->hash = h;
  i->hnext = htab[h & (HSIZE - 1)];
  htab[h & (HSIZE - 1)] = i;
  return i;
}
Ident *intern(const char *s, int n) {
  u32 h = 2166136261u;
  for (int i = 0; i < n; i++) h = (h ^ (u8)s[i]) * 16777619u;
  return intern_h(s, n, h ^ (h >> 15));
}
Ident *intern0(const char *s) { return intern(s, strlen(s)); }

char *tok_text(Tok *t) {
  if (t->kind == T_EOF) return "end of file";
  return save(t->s, t->len);
}

static struct { char *name; int kw; } keywords[] = {
  {"auto", K_AUTO}, {"break", K_BREAK}, {"case", K_CASE}, {"char", K_CHAR},
  {"const", K_CONST}, {"continue", K_CONTINUE}, {"default", K_DEFAULT},
  {"do", K_DO}, {"double", K_DOUBLE}, {"else", K_ELSE}, {"enum", K_ENUM},
  {"extern", K_EXTERN}, {"float", K_FLOAT}, {"for", K_FOR}, {"goto", K_GOTO},
  {"if", K_IF}, {"inline", K_INLINE}, {"int", K_INT}, {"long", K_LONG},
  {"register", K_REGISTER}, {"restrict", K_RESTRICT}, {"return", K_RETURN},
  {"short", K_SHORT}, {"signed", K_SIGNED}, {"sizeof", K_SIZEOF},
  {"static", K_STATIC}, {"struct", K_STRUCT}, {"switch", K_SWITCH},
  {"typedef", K_TYPEDEF}, {"union", K_UNION}, {"unsigned", K_UNSIGNED},
  {"void", K_VOID}, {"volatile", K_VOLATILE}, {"while", K_WHILE},
  {"_Bool", K_BOOL}, {"_Alignof", K_ALIGNOF}, {"_Alignas", K_ALIGNAS},
  {"_Generic", K_GENERIC}, {"_Static_assert", K_STATIC_ASSERT},
  {"_Noreturn", K_NORETURN}, {"typeof", K_TYPEOF}, {"__typeof__", K_TYPEOF},
  {"__attribute__", K_ATTRIBUTE}, {"__attribute", K_ATTRIBUTE},
  {"__extension__", K_EXTENSION}, {"__inline", K_INLINE},
  {"__inline__", K_INLINE}, {"__const", K_CONST}, {"__volatile__", K_VOLATILE},
  {"__volatile", K_VOLATILE}, {"__signed__", K_SIGNED},
  {"__restrict", K_RESTRICT}, {"__restrict__", K_RESTRICT},
  {"__asm__", K_ASM}, {"asm", K_ASM}, {"__alignof__", K_ALIGNOF},
  {0, 0}
};

static u8 cclass[256];   // 1 identifier start, 2 digit, 4 space

void lex_init(void) {
  for (int i = 0; keywords[i].name; i++) intern0(keywords[i].name)->kw = keywords[i].kw;
  for (int c = 0; c < 256; c++) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 128) cclass[c] = 1;
    if (c >= '0' && c <= '9') cclass[c] = 2;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') cclass[c] = 4;
  }
}

static File *files;
int stat_lines, stat_files;

File *open_file(const char *path) {
  File *f;
  for (f = files; f; f = f->next) if (!strcmp(f->path, path)) return f;
  FILE *fp = fopen(path, "rb");
  if (!fp) return NULL;
  fseek(fp, 0, SEEK_END);
  long n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  if (n < 0) { fclose(fp); return NULL; }
  char *buf = malloc(n + 2);
  if (!buf) fatal("out of memory");
  n = fread(buf, 1, n, fp);
  fclose(fp);
  buf[n] = 0;
  f = alloc(sizeof(File));
  f->path = save(path, strlen(path));
  // Normalize newlines and remove backslash-newline splices. Removed newlines
  // are put back at the end of the logical line, so line numbers stay right.
  char *r = buf, *w = buf, *e = buf + n;
  int pending = 0;
  if (n >= 3 && (u8)r[0] == 0xEF && (u8)r[1] == 0xBB && (u8)r[2] == 0xBF) r += 3;
  while (r < e) {
    char c = *r;
    if (c == '\\') {
      if (r[1] == '\n') { r += 2; pending++; continue; }
      if (r[1] == '\r' && r[2] == '\n') { r += 3; pending++; continue; }
    } else if (c == '\r') {
      r++;
      if (*r != '\n') *w++ = '\n';
      continue;
    } else if (c == '\n') {
      while (pending) { *w++ = '\n'; pending--; }
    }
    *w++ = c;
    r++;
  }
  *w = 0;
  f->text = buf;
  f->next = files;
  files = f;
  stat_files++;
  return f;
}

static int punct(char *p, int *len) {
  int c = (u8)p[0], d = (u8)p[1], e = d ? (u8)p[2] : 0;
  *len = 2;
  switch (c) {
  case '.': if (d == '.' && e == '.') { *len = 3; return P_ELL; } break;
  case '-': if (d == '>') return P_ARROW; if (d == '-') return P_DEC; if (d == '=') return P_SUBEQ; break;
  case '+': if (d == '+') return P_INC; if (d == '=') return P_ADDEQ; break;
  case '<':
    if (d == '<') { if (e == '=') { *len = 3; return P_SHLEQ; } return P_SHL; }
    if (d == '=') return P_LE;
    if (d == ':') return '[';
    if (d == '%') return '{';
    break;
  case '>':
    if (d == '>') { if (e == '=') { *len = 3; return P_SHREQ; } return P_SHR; }
    if (d == '=') return P_GE;
    break;
  case '=': if (d == '=') return P_EQ; break;
  case '!': if (d == '=') return P_NE; break;
  case '&': if (d == '&') return P_ANDAND; if (d == '=') return P_ANDEQ; break;
  case '|': if (d == '|') return P_OROR; if (d == '=') return P_OREQ; break;
  case '*': if (d == '=') return P_MULEQ; break;
  case '/': if (d == '=') return P_DIVEQ; break;
  case '%': if (d == '=') return P_MODEQ; if (d == ':') return '#'; if (d == '>') return '}'; break;
  case '^': if (d == '=') return P_XOREQ; break;
  case ':': if (d == '>') return ']'; break;
  case '#': if (d == '#') return P_PASTE; break;
  }
  *len = 1;
  return c;
}

Tok *tokenize(File *f) {
  if (f->toks) return f->toks;
  char *p = f->text;
  int line = 1, bol = 1, sp = 0;
  Tok head, *tail = &head;
  head.next = NULL;
  for (;;) {
    int c = (u8)*p;
    if (cclass[c] == 4) { p++; sp = 1; continue; }
    if (c == '\n') { p++; line++; bol = 1; sp = 0; continue; }
    if (c == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
    if (c == '/' && p[1] == '*') {
      char *q = p + 2;
      int start = line;
      while (*q && !(q[0] == '*' && q[1] == '/')) if (*q++ == '\n') line++;
      if (!*q) { Tok t; memset(&t, 0, sizeof t); t.file = f; t.line = start; t.s = p; error_at(&t, "unterminated comment"); }
      p = q + 2;
      sp = 1;
      continue;
    }
    Tok *t = alloc(sizeof(Tok));
    t->file = f;
    t->line = line;
    t->bol = bol;
    t->sp = sp;
    t->s = p;
    bol = sp = 0;
    tail = tail->next = t;
    if (!c) { t->bol = 1; break; }
    char *q = p;
    if (cclass[c] == 1) {
      u32 h = 2166136261u;
      while (cclass[(u8)*q] & 3) h = (h ^ (u8)*q++) * 16777619u;
      if ((*q == '"' || *q == '\'') && q - p <= 2 &&
          (*p == 'L' || *p == 'u' || *p == 'U')) goto literal;
      t->kind = T_ID;
      t->id = intern_h(p, q - p, h ^ (h >> 15));
    } else if (cclass[c] == 2 || (c == '.' && cclass[(u8)p[1]] == 2)) {
      t->kind = T_NUM;
      q++;
      for (;;) {
        if ((*q == '+' || *q == '-') && (q[-1] == 'e' || q[-1] == 'E' || q[-1] == 'p' || q[-1] == 'P')) q++;
        else if ((cclass[(u8)*q] & 3) || *q == '.') q++;
        else break;
      }
    } else if (c == '"' || c == '\'') {
      char quote;
    literal:
      quote = *q++;
      t->kind = quote == '"' ? T_STR : T_CHR;
      while (*q != quote) {
        if (*q == '\\' && q[1]) q++;
        if (*q == '\n' || !*q) {
          // An apostrophe inside skipped text is not an error until it is used.
          t->kind = T_PUNCT; t->op = 1; break;
        }
        q++;
      }
      if (*q == quote) q++;
    } else {
      int n;
      t->kind = T_PUNCT;
      t->op = punct(p, &n);
      q = p + n;
    }
    t->len = q - p;
    p = q;
  }
  stat_lines += line - 1;
  f->toks = head.next;
  return f->toks;
}

void pp_reset_macros(void) {
  for (int i = 0; i < HSIZE; i++)
    for (Ident *d = htab[i]; d; d = d->hnext) d->macro = NULL;
  for (File *f = files; f; f = f->next) f->once = 0;
}
