#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

// Everything the host provides for files.
int __host_open(const char *path, int flags);
int __host_close(int fd);
int __host_read(int fd, void *p, int n);
int __host_write(int fd, const void *p, int n);
int __host_seek(int fd, int off, int whence);
int __host_unlink(const char *path);
int __host_rename(const char *a, const char *b);

int open(const char *path, int flags, ...) { int fd = __host_open(path, flags); if (fd < 0) { errno = ENOENT; return -1; } return fd; }
int close(int fd) { return __host_close(fd); }
int read(int fd, void *p, size_t n) { return __host_read(fd, p, n); }
int write(int fd, const void *p, size_t n) { return __host_write(fd, p, n); }
off_t lseek(int fd, off_t off, int whence) { return __host_seek(fd, off, whence); }
int access(const char *path, int mode) { int fd = __host_open(path, 0); if (fd < 0) { errno = ENOENT; return -1; } __host_close(fd); return 0; }
int unlink(const char *path) { return __host_unlink(path); }
int fstat(int fd, struct stat *st) {
  int at = __host_seek(fd, 0, 1);
  if (at < 0) return -1;
  st->st_mode = 0100644;
  st->st_size = __host_seek(fd, 0, 2);
  st->st_mtime = 0;
  __host_seek(fd, at, 0);
  return 0;
}
int stat(const char *path, struct stat *st) { int fd = open(path, 0); if (fd < 0) return -1; fstat(fd, st); close(fd); return 0; }
int mkdir(const char *path, mode_t mode) { return 0; }
int isatty(int fd) { return 0; }
char *getcwd(char *s, size_t n) { return strcpy(s, "/"); }
int getpid(void) { return 1; }
int remove(const char *path) { if (__host_unlink(path) < 0) { errno = ENOENT; return -1; } return 0; }
int rename(const char *a, const char *b) { if (__host_rename(a, b) < 0) { errno = ENOENT; return -1; } return 0; }

struct FILE {
  FILE *next;
  int fd, mode;                    // mode: 1 readable, 2 writable
  int r, n, w;                     // read position, bytes read, bytes to write
  int eof, err, line, back;        // back: pushed-back character + 1
  unsigned char *buf;
};
static unsigned char b0[BUFSIZ], b1[BUFSIZ], b2[512];
static FILE f0 = {0, 0, 1, 0, 0, 0, 0, 0, 0, 0, b0};
static FILE f1 = {0, 1, 2, 0, 0, 0, 0, 0, 1, 0, b1};
static FILE f2 = {0, 2, 2, 0, 0, 0, 0, 0, 1, 0, b2};
#undef stdin
#undef stdout
#undef stderr
FILE *stdin = &f0, *stdout = &f1, *stderr = &f2;
static FILE *opened;

int fflush(FILE *f) {
  if (!f) { fflush(stdout); fflush(stderr); for (f = opened; f; f = f->next) fflush(f); return 0; }
  int at = 0;
  while (at < f->w) {
    int k = __host_write(f->fd, f->buf + at, f->w - at);
    if (k <= 0) { f->err = 1; f->w = 0; return EOF; }
    at += k;
  }
  f->w = 0;
  return 0;
}
void __flush_all(void) { fflush(NULL); }

FILE *fopen(const char *path, const char *mode) {
  int plus = strchr(mode, '+') != NULL;
  int flags = mode[0] == 'r' ? (plus ? O_RDWR : O_RDONLY) : (plus ? O_RDWR : O_WRONLY) | O_CREAT | (mode[0] == 'a' ? O_APPEND : O_TRUNC);
  int fd = open(path, flags);
  if (fd < 0) return NULL;
  FILE *f = calloc(1, sizeof(FILE) + BUFSIZ);
  f->buf = (unsigned char *)(f + 1);
  f->fd = fd;
  f->mode = plus ? 3 : mode[0] == 'r' ? 1 : 2;
  f->next = opened;
  opened = f;
  return f;
}
FILE *freopen(const char *path, const char *mode, FILE *f) { return NULL; }
int fclose(FILE *f) {
  int r = fflush(f);
  if (f == stdin || f == stdout || f == stderr) return r;
  __host_close(f->fd);
  for (FILE **p = &opened; *p; p = &(*p)->next) if (*p == f) { *p = f->next; break; }
  free(f);
  return r;
}
static int fill(FILE *f) {
  if (f->w) fflush(f);
  if (f == stdin) fflush(stdout);
  f->r = 0;
  f->n = __host_read(f->fd, f->buf, BUFSIZ);
  if (f->n <= 0) { if (f->n < 0) f->err = 1; else f->eof = 1; f->n = 0; return 0; }
  return 1;
}
int fgetc(FILE *f) {
  if (f->back) { int c = f->back - 1; f->back = 0; return c; }
  if (f->r >= f->n && !fill(f)) return EOF;
  return f->buf[f->r++];
}
int getc(FILE *f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *f) { if (c == EOF) return EOF; f->back = (unsigned char)c + 1; f->eof = 0; return c; }
char *fgets(char *s, int n, FILE *f) {
  char *p = s;
  while (n > 1) {
    int c = fgetc(f);
    if (c == EOF) break;
    *p++ = c; n--;
    if (c == '\n') break;
  }
  if (p == s) return NULL;
  *p = 0;
  return s;
}
size_t fread(void *p, size_t size, size_t n, FILE *f) {
  size_t want = size * n, got = 0;
  char *d = p;
  if (!want) return 0;
  if (f->back) { *d++ = f->back - 1; f->back = 0; got++; }
  while (got < want) {
    int have = f->n - f->r;
    if (!have) {
      if (want - got >= BUFSIZ) {  // straight to the caller
        int k = __host_read(f->fd, d, want - got);
        if (k <= 0) { f->eof = 1; break; }
        d += k; got += k;
        continue;
      }
      if (!fill(f)) break;
      have = f->n;
    }
    if (have > want - got) have = want - got;
    memcpy(d, f->buf + f->r, have);
    f->r += have; d += have; got += have;
  }
  return got / size;
}
static void out(FILE *f, const char *s, int n) {
  if (f->r < f->n) { __host_seek(f->fd, f->r - f->n, 1); }
  f->r = f->n = 0;
  int cap = f == stderr ? 512 : BUFSIZ;
  if (n >= cap) { fflush(f); while (n > 0) { int k = __host_write(f->fd, s, n); if (k <= 0) { f->err = 1; return; } s += k; n -= k; } return; }
  if (f->w + n > cap) fflush(f);
  memcpy(f->buf + f->w, s, n);
  f->w += n;
  if (f->line && memchr(s, '\n', n)) fflush(f);
}
size_t fwrite(const void *p, size_t size, size_t n, FILE *f) { if (!(f->mode & 2)) { f->err = 1; return 0; } out(f, p, size * n); return f->err ? 0 : n; }
int fputc(int c, FILE *f) { char b = c; out(f, &b, 1); return (unsigned char)c; }
int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char *s, FILE *f) { out(f, s, strlen(s)); return 0; }
int puts(const char *s) { fputs(s, stdout); fputc('\n', stdout); return 0; }
int fseek(FILE *f, long off, int wh) {
  if (f->w) fflush(f);
  if (wh == SEEK_CUR) off -= f->n - f->r + (f->back != 0);
  f->r = f->n = f->back = f->eof = 0;
  return __host_seek(f->fd, off, wh) < 0 ? -1 : 0;
}
long ftell(FILE *f) { return __host_seek(f->fd, 0, 1) + f->w - (f->n - f->r) - (f->back != 0); }
void rewind(FILE *f) { fseek(f, 0, 0); f->err = 0; }
int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->err; }
void clearerr(FILE *f) { f->err = f->eof = 0; }
int fileno(FILE *f) { return f->fd; }
int setvbuf(FILE *f, char *buf, int mode, size_t n) { return 0; }
void setbuf(FILE *f, char *buf) {}
void perror(const char *s) { fprintf(stderr, "%s: %s\n", s, strerror(errno)); }
char *tmpnam(char *s) { static int n; static char b[32]; if (!s) s = b; sprintf(s, "/tmp/t%d", n++); return s; }
FILE *tmpfile(void) { return fopen(tmpnam(NULL), "w+"); }

// ---------------------------------------------------------------- printf
typedef struct { FILE *f; char *s; size_t cap; int n; } Out;
static void put(Out *o, const char *s, int n) {
  if (n <= 0) return;
  if (o->f) out(o->f, s, n);
  else for (int i = 0; i < n; i++) if ((size_t)(o->n + i) < o->cap) o->s[o->n + i] = s[i];
  o->n += n;
}
static void pad(Out *o, char c, int n) {
  char b[32];
  if (n <= 0) return;
  memset(b, c, 32);
  while (n > 0) { put(o, b, n > 32 ? 32 : n); n -= 32; }
}

// All decimal digits of a finite positive double, exactly.
static char digs[1100]; static int ndig, point;   // value = 0.DIGITS * 10^point
static void decimal(double v) {
  static uint32_t b[130];          // base 10^9, least significant first
  int e, n = 0, k = 0;
  uint64_t m = (uint64_t)(frexp(v, &e) * 9007199254740992.0);
  e -= 53;
  while (!(m & 1)) { m >>= 1; e++; }
  while (m) { b[n++] = m % 1000000000; m /= 1000000000; }
  uint32_t f = 2;
  int c = e;
  if (e < 0) { f = 5; c = k = -e; } // m / 2^k == m * 5^k / 10^k
  while (c > 0) {
    int step = f == 2 ? (c > 29 ? 29 : c) : (c > 12 ? 12 : c);
    uint64_t mul = 1, carry = 0;
    for (int i = 0; i < step; i++) mul *= f;
    for (int i = 0; i < n; i++) { carry += b[i] * mul; b[i] = carry % 1000000000; carry /= 1000000000; }
    if (carry) b[n++] = carry;
    c -= step;
  }
  ndig = 0;
  for (int i = n - 1; i >= 0; i--) {
    char t[9];
    uint32_t x = b[i];
    for (int j = 8; j >= 0; j--) { t[j] = '0' + x % 10; x /= 10; }
    int j = 0;
    if (i == n - 1) while (j < 8 && t[j] == '0') j++;
    for (; j < 9; j++) digs[ndig++] = t[j];
  }
  point = ndig - k;
}
static void round_to(int n) {      // keep n digits, half to even
  if (n >= ndig) return;
  if (n < 0) { ndig = 0; return; }
  int up = digs[n] > '5';
  if (digs[n] == '5') {
    for (int i = n + 1; i < ndig; i++) if (digs[i] != '0') up = 1;
    if (!up) up = n && (digs[n - 1] & 1);
  }
  ndig = n;
  if (!up) return;
  while (n && digs[n - 1] == '9') digs[--n] = '0';
  if (n) digs[n - 1]++;
  else { memmove(digs + 1, digs, ndig); digs[0] = '1'; if (!ndig) ndig = 1; point++; }
}

static void fmt_double(Out *o, double v, int conv, int width, int prec, int left, int zero, int plus, int space, int alt) {
  char sign = signbit(v) ? '-' : plus ? '+' : space ? ' ' : 0;
  int up = isupper(conv), n;
  static char b[1600];
  char *w = b;
  conv = tolower(conv);
  v = fabs(v);
  if (isnan(v) || isinf(v)) {
    strcpy(b, isnan(v) ? (up ? "NAN" : "nan") : (up ? "INF" : "inf"));
    w = b + 3;
    zero = 0;
  } else if (conv == 'a') {
    int e = 0;
    uint64_t m = 0;
    if (v != 0) { m = (uint64_t)(frexp(v, &e) * 9007199254740992.0); e--; }
    if (prec >= 0 && prec < 13) { int s = 52 - prec * 4; uint64_t half = 1ull << (s - 1), rest = m & ((1ull << s) - 1); m >>= s; if (rest > half || (rest == half && (m & 1))) m++; m <<= s; }
    w += sprintf(w, "0x%d", (int)(m >> 52));
    m &= 0xFFFFFFFFFFFFFull;
    if (m || prec > 0 || alt) *w++ = '.';
    for (int i = 0; prec < 0 ? m != 0 : i < prec; i++) { *w++ = "0123456789abcdef"[m >> 48]; m = (m << 4) & 0xFFFFFFFFFFFFFull; }
    w += sprintf(w, "p%+d", e);
    if (up) for (char *q = b; q < w; q++) *q = toupper(*q);
  } else {
    if (prec < 0) prec = 6;
    if (prec > 1000) prec = 1000;
    if (v == 0) { ndig = 0; point = 1; } else decimal(v);
    int strip = 0;
    if (conv == 'g') {
      if (!prec) prec = 1;
      if (v != 0) round_to(prec);
      int x = point - 1;
      if (v == 0) x = 0;
      if (x < -4 || x >= prec) { conv = 'e'; prec--; } else { conv = 'f'; prec -= x + 1; }
      strip = !alt;
    }
    if (conv == 'f') {
      if (v != 0) round_to(point + prec);
      int i = 0;
      if (point <= 0) *w++ = '0';
      for (; i < point; i++) *w++ = i < ndig ? digs[i] : '0';
      if (prec || alt) *w++ = '.';
      for (int k = 0; k < prec; k++) { int j = point + k; *w++ = j >= 0 && j < ndig ? digs[j] : '0'; }
      if (strip && prec) { while (w[-1] == '0') w--; if (w[-1] == '.') w--; }
    } else {
      if (v != 0) round_to(prec + 1);
      *w++ = ndig ? digs[0] : '0';
      if (prec || alt) *w++ = '.';
      for (int k = 1; k <= prec; k++) *w++ = k < ndig ? digs[k] : '0';
      if (strip && prec) { while (w[-1] == '0') w--; if (w[-1] == '.') w--; }
      int x = v == 0 ? 0 : point - 1;
      *w++ = up ? 'E' : 'e';
      *w++ = x < 0 ? '-' : '+';
      if (x < 0) x = -x;
      if (x >= 100) *w++ = '0' + x / 100;
      *w++ = '0' + x / 10 % 10;
      *w++ = '0' + x % 10;
    }
  }
  n = w - b + (sign != 0);
  if (!left && !zero) pad(o, ' ', width - n);
  if (sign) put(o, &sign, 1);
  if (!left && zero) pad(o, '0', width - n);
  put(o, b, w - b);
  if (left) pad(o, ' ', width - n);
}

static int format(Out *o, const char *f, va_list ap) {
  for (;;) {
    const char *p = f;
    while (*p && *p != '%') p++;
    put(o, f, p - f);
    if (!*p) return o->n;
    f = p + 1;
    int left = 0, zero = 0, plus = 0, space = 0, alt = 0, width = 0, prec = -1, size = 0;
    for (;; f++) {
      if (*f == '-') left = 1; else if (*f == '0') zero = 1; else if (*f == '+') plus = 1;
      else if (*f == ' ') space = 1; else if (*f == '#') alt = 1; else break;
    }
    if (*f == '*') { width = va_arg(ap, int); f++; if (width < 0) { left = 1; width = -width; } }
    else while (isdigit((unsigned char)*f)) width = width * 10 + *f++ - '0';
    if (*f == '.') {
      f++;
      prec = 0;
      if (*f == '*') { prec = va_arg(ap, int); f++; }
      else while (isdigit((unsigned char)*f)) prec = prec * 10 + *f++ - '0';
    }
    for (;; f++) {
      if (*f == 'l') size++;
      else if (*f == 'h') size--;
      else if (*f == 'j') size = 2;
      else if (*f != 'z' && *f != 't' && *f != 'L' && *f != 'q') break;
    }
    int c = *f++;
    char b[72], *e = b + 72, *w = e, sign = 0;
    unsigned long long u;
    switch (c) {
    case 0: return o->n;
    case '%': put(o, "%", 1); break;
    case 'c':
      b[0] = va_arg(ap, int);
      if (!left) pad(o, ' ', width - 1);
      put(o, b, 1);
      if (left) pad(o, ' ', width - 1);
      break;
    case 's': {
      const char *s = va_arg(ap, char *);
      if (!s) s = "(null)";
      int n = prec >= 0 ? (int)strnlen(s, prec) : (int)strlen(s);
      if (!left) pad(o, ' ', width - n);
      put(o, s, n);
      if (left) pad(o, ' ', width - n);
      break;
    }
    case 'n': *va_arg(ap, int *) = o->n; break;
    case 'd': case 'i': {
      long long v = size >= 2 ? va_arg(ap, long long) : va_arg(ap, int);
      if (size == -1) v = (short)v; else if (size <= -2) v = (signed char)v;
      sign = v < 0 ? '-' : plus ? '+' : space ? ' ' : 0;
      u = v < 0 ? 0 - (unsigned long long)v : v;
      if (u >> 32) while (u) { *--w = '0' + u % 10; u /= 10; }
      else { unsigned x = u; while (x) { *--w = '0' + x % 10; x /= 10; } }
      goto number;
    }
    case 'u': case 'x': case 'X': case 'o': case 'p': {
      if (c == 'p') { u = va_arg(ap, unsigned); alt = 1; c = 'x'; if (!u) { put(o, "(nil)", 5); break; } }
      else {
        u = size >= 2 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
        if (size == -1) u = (unsigned short)u; else if (size <= -2) u = (unsigned char)u;
      }
      int nz = u != 0;
      if (c == 'u') while (u) { *--w = '0' + u % 10; u /= 10; }
      else if (c == 'o') { while (u) { *--w = '0' + (u & 7); u >>= 3; } if (alt && prec <= e - w) prec = e - w + 1; }
      else { while (u) { *--w = (c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef")[u & 15]; u >>= 4; } }
      if (alt && nz && c != 'u' && c != 'o') {
        int n = e - w, d = prec > n ? prec : n;
        if (prec < 0 && zero && !left && width - 2 > d) d = width - 2;
        if (!left) pad(o, ' ', width - d - 2);
        put(o, c == 'X' ? "0X" : "0x", 2);
        pad(o, '0', d - n);
        put(o, w, n);
        if (left) pad(o, ' ', width - d - 2);
        break;
      }
    number:;
      int n = e - w;
      int d = prec < 0 ? (n ? n : 1) : prec > n ? prec : n;
      if (prec < 0 && zero && !left && width - (sign != 0) > d) d = width - (sign != 0);
      int total = d + (sign != 0);
      if (!left) pad(o, ' ', width - total);
      if (sign) put(o, &sign, 1);
      pad(o, '0', d - n);
      put(o, w, n);
      if (left) pad(o, ' ', width - total);
      break;
    }
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
      fmt_double(o, va_arg(ap, double), c, width, prec, left, zero, plus, space, alt);
      break;
    default: put(o, "%", 1); b[0] = c; put(o, b, 1);
    }
  }
}
int vfprintf(FILE *f, const char *fmt, va_list ap) { Out o = {0}; o.f = f; return format(&o, fmt, ap); }
int vsnprintf(char *s, size_t n, const char *fmt, va_list ap) {
  Out o = {0};
  o.s = s; o.cap = n;
  int r = format(&o, fmt, ap);
  if (n) s[(size_t)r < n ? r : n - 1] = 0;
  return r;
}
int vsprintf(char *s, const char *fmt, va_list ap) { return vsnprintf(s, 0x7FFFFFFF, fmt, ap); }
int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(stdout, fmt, ap); va_end(ap); return r; }
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }
int sprintf(char *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsprintf(s, fmt, ap); va_end(ap); return r; }
int snprintf(char *s, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(s, n, fmt, ap); va_end(ap); return r; }

// ---------------------------------------------------------------- scanf
typedef struct { FILE *f; const char *s; int n; } In;
static int in_get(In *i) { int c = i->f ? fgetc(i->f) : *i->s ? (unsigned char)*i->s++ : EOF; if (c != EOF) i->n++; return c; }
static void in_back(In *i, int c) { if (c == EOF) return; i->n--; if (i->f) ungetc(c, i->f); else i->s--; }
static int scan(In *in, const char *f, va_list ap) {
  int got = 0, c;
  for (; *f; f++) {
    if (isspace((unsigned char)*f)) { while (isspace(c = in_get(in))) ; in_back(in, c); continue; }
    if (*f != '%') { c = in_get(in); if (c != (unsigned char)*f) { in_back(in, c); return got ? got : c == EOF ? EOF : 0; } continue; }
    f++;
    int skip = 0, width = 0, size = 0;
    if (*f == '*') { skip = 1; f++; }
    while (isdigit((unsigned char)*f)) width = width * 10 + *f++ - '0';
    for (;; f++) { if (*f == 'l') size++; else if (*f == 'h') size--; else if (*f != 'z' && *f != 'L') break; }
    if (*f == 'n') { *va_arg(ap, int *) = in->n; continue; }
    if (*f != 'c' && *f != '[' && *f != '%') { while (isspace(c = in_get(in))) ; in_back(in, c); }
    c = in_get(in);
    if (c == EOF) return got ? got : EOF;
    if (*f == '%') { if (c != '%') { in_back(in, c); return got; } continue; }
    if (*f == 'c') {
      char *d = skip ? NULL : va_arg(ap, char *);
      if (!width) width = 1;
      while (width-- && c != EOF) { if (d) *d++ = c; if (width) c = in_get(in); }
      if (!skip) got++;
      continue;
    }
    if (*f == 's' || *f == '[') {
      unsigned char set[256];
      int neg = 0;
      if (*f == 's') for (int i = 0; i < 256; i++) set[i] = !isspace(i);
      else {
        memset(set, 0, 256);
        f++;
        if (*f == '^') { neg = 1; f++; }
        do {
          if (f[1] == '-' && f[2] != ']' && f[2]) { for (int i = (unsigned char)f[0]; i <= (unsigned char)f[2]; i++) set[i] = 1; f += 3; }
          else set[(unsigned char)*f++] = 1;
        } while (*f && *f != ']');
        if (neg) for (int i = 0; i < 256; i++) set[i] = !set[i];
      }
      char *d = skip ? NULL : va_arg(ap, char *);
      int n = 0;
      if (!width) width = 0x7FFFFFFF;
      while (c != EOF && n < width && set[c]) { if (d) *d++ = c; n++; c = in_get(in); }
      in_back(in, c);
      if (!n) return got;
      if (d) *d = 0;
      if (!skip) got++;
      continue;
    }
    char b[64];
    int n = 0, flo = strchr("fFeEgG", *f) != NULL;
    if (!width || width > 63) width = 63;
    while (c != EOF && n < width) {
      int ok = isdigit(c) || ((c == '-' || c == '+') && (!n || (flo && (b[n - 1] | 32) == 'e'))) ||
        (flo ? c == '.' || (c | 32) == 'e' : (*f == 'x' || *f == 'X' || *f == 'i' || *f == 'p') && (isxdigit(c) || ((c | 32) == 'x' && n && b[n - 1] == '0')));
      if (!ok) break;
      b[n++] = c;
      c = in_get(in);
    }
    in_back(in, c);
    b[n] = 0;
    char *e;
    if (flo) {
      double v = strtod(b, &e);
      if (e == b) return got;
      if (!skip) { if (size) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = v; got++; }
      continue;
    }
    int base = *f == 'i' ? 0 : *f == 'x' || *f == 'X' || *f == 'p' ? 16 : *f == 'o' ? 8 : 10;
    long long v = (long long)strtoull(b, &e, base);
    if (e == b) return got;
    if (skip) continue;
    if (size >= 2) *va_arg(ap, long long *) = v;
    else if (size == -1) *va_arg(ap, short *) = v;
    else if (size <= -2) *va_arg(ap, char *) = v;
    else *va_arg(ap, int *) = v;
    got++;
  }
  return got;
}
int fscanf(FILE *f, const char *fmt, ...) { In i = {0}; i.f = f; va_list ap; va_start(ap, fmt); int r = scan(&i, fmt, ap); va_end(ap); return r; }
int scanf(const char *fmt, ...) { In i = {0}; i.f = stdin; va_list ap; va_start(ap, fmt); int r = scan(&i, fmt, ap); va_end(ap); return r; }
int sscanf(const char *s, const char *fmt, ...) { In i = {0}; i.s = s; va_list ap; va_start(ap, fmt); int r = scan(&i, fmt, ap); va_end(ap); return r; }
