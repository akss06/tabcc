#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <signal.h>
#include <locale.h>

int errno;
void __host_exit(int code);
void __flush_all(void);

static void (*exits[32])(void); static int nexits;
int atexit(void (*f)(void)) { if (nexits == 32) return -1; exits[nexits++] = f; return 0; }
void _Exit(int code) { __host_exit(code); __builtin_trap(); }
void exit(int code) { while (nexits) exits[--nexits](); __flush_all(); _Exit(code); }
void abort(void) { __flush_all(); fprintf(stderr, "aborted\n"); _Exit(134); }
void __assert_fail(const char *what, const char *file, int line) {
  __flush_all();
  fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, what);
  _Exit(134);
}

static unsigned long long strtox(const char *s, char **end, int base, int bits, int sgn) {
  const char *p = s, *start;
  int neg = 0, over = 0, any = 0;
  unsigned long long v = 0, max = bits == 64 ? ~0ull : 0xFFFFFFFFull;
  while (isspace((unsigned char)*p)) p++;
  if (*p == '+' || *p == '-') neg = *p++ == '-';
  if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && isxdigit((unsigned char)p[2])) { p += 2; base = 16; }
  else if (base == 0) base = *p == '0' ? 8 : 10;
  start = p;
  for (;; p++) {
    int c = (unsigned char)*p, d = isdigit(c) ? c - '0' : isalpha(c) ? (c | 32) - 'a' + 10 : 99;
    if (d >= base) break;
    any = 1;
    if (v > (max - d) / base) over = 1;
    else v = v * base + d;
  }
  (void)start;
  if (end) *end = (char *)(any ? p : s);
  if (sgn) {
    unsigned long long lim = (max >> 1) + neg;
    if (over || v > lim) { errno = ERANGE; v = lim; }
  } else if (over) { errno = ERANGE; return max; }
  return neg ? 0 - v : v;
}
long strtol(const char *s, char **e, int b) { return (long)strtox(s, e, b, 32, 1); }
unsigned long strtoul(const char *s, char **e, int b) { return (unsigned long)strtox(s, e, b, 32, 0); }
long long strtoll(const char *s, char **e, int b) { return (long long)strtox(s, e, b, 64, 1); }
unsigned long long strtoull(const char *s, char **e, int b) { return strtox(s, e, b, 64, 0); }
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
long atol(const char *s) { return strtol(s, NULL, 10); }
long long atoll(const char *s) { return strtoll(s, NULL, 10); }
double atof(const char *s) { return strtod(s, NULL); }

// ---------------------------------------------------------------- strtod
// An estimate from floating point, corrected with exact integer comparisons.
typedef struct { unsigned d[160]; int n; } Big;
static void big_mul(Big *b, unsigned m, unsigned add) {
  unsigned long long c = add;
  for (int i = 0; i < b->n; i++) { c += (unsigned long long)b->d[i] * m; b->d[i] = (unsigned)c; c >>= 32; }
  if (c && b->n < 160) b->d[b->n++] = (unsigned)c;
}
static void big_pow(Big *b, unsigned m, int e) { while (e-- > 0) big_mul(b, m, 0); }
static void big_pow5(Big *b, int e) { while (e >= 13) { big_mul(b, 1220703125u, 0); e -= 13; } big_pow(b, 5, e); }
static void big_shl(Big *b, int s) {
  int w = s >> 5;
  s &= 31;
  if (s) big_mul(b, 1u << s, 0);
  if (!w || !b->n) return;
  if (b->n + w > 160) w = 160 - b->n;
  for (int i = b->n - 1; i >= 0; i--) b->d[i + w] = b->d[i];
  for (int i = 0; i < w; i++) b->d[i] = 0;
  b->n += w;
}
static int big_cmp(Big *a, Big *b) {
  if (a->n != b->n) return a->n < b->n ? -1 : 1;
  for (int i = a->n - 1; i >= 0; i--) if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
  return 0;
}
static void big_set(Big *b, unsigned long long v) {
  b->n = 0;
  if (v) { b->d[b->n++] = (unsigned)v; if (v >> 32) b->d[b->n++] = (unsigned)(v >> 32); }
}
static double from_bits(unsigned long long u) { double d; memcpy(&d, &u, 8); return d; }
static unsigned long long to_bits(double d) { unsigned long long u; memcpy(&u, &d, 8); return u; }

// Compare the decimal D * 10^e with m * 2^k.
static int dec_cmp(Big *D, int e, unsigned long long m, int k) {
  static Big a, b;
  int two = e - k;                 // factor 2^e moves across
  a = *D;
  big_set(&b, m);
  if (e > 0) big_pow5(&a, e); else big_pow5(&b, -e);
  if (two > 0) big_shl(&a, two); else big_shl(&b, -two);
  return big_cmp(&a, &b);
}

double strtod(const char *s, char **end) {
  static const double p10[] = {1e0,1e1,1e2,1e3,1e4,1e5,1e6,1e7,1e8,1e9,1e10,1e11,1e12,1e13,1e14,1e15,1e16,1e17,1e18,1e19,1e20,1e21,1e22};
  const char *p = s;
  int neg = 0, any = 0, nd = 0, e = 0, sticky = 0;
  unsigned long long top = 0;
  int topd = 0;
  static Big D;
  while (isspace((unsigned char)*p)) p++;
  if (*p == '+' || *p == '-') neg = *p++ == '-';
  if (!strncasecmp(p, "inf", 3)) {
    p += strncasecmp(p, "infinity", 8) ? 3 : 8;
    if (end) *end = (char *)p;
    return neg ? -HUGE_VAL : HUGE_VAL;
  }
  if (!strncasecmp(p, "nan", 3)) { if (end) *end = (char *)p + 3; return NAN; }
  if (p[0] == '0' && (p[1] | 32) == 'x' && (isxdigit((unsigned char)p[2]) || (p[2] == '.' && isxdigit((unsigned char)p[3])))) {
    double v = 0;
    int dot = 0;
    for (p += 2;; p++) {
      if (*p == '.' && !dot) { dot = 1; continue; }
      if (!isxdigit((unsigned char)*p)) break;
      int d = isdigit((unsigned char)*p) ? *p - '0' : (*p | 32) - 'a' + 10;
      if (v < 9007199254740992.0) { v = v * 16 + d; if (dot) e -= 4; } else if (!dot) e += 4;
    }
    if ((*p | 32) == 'p') {
      char *q;
      long x = strtol(p + 1, &q, 10);
      if (q != p + 1) { e += x; p = q; }
    }
    if (end) *end = (char *)p;
    v = ldexp(v, e);
    return neg ? -v : v;
  }
  D.n = 0;
  int dot = 0;
  for (;; p++) {
    if (*p == '.' && !dot) { dot = 1; continue; }
    if (!isdigit((unsigned char)*p)) break;
    any = 1;
    int d = *p - '0';
    if (dot) e--;
    if (!nd && !d) continue;
    if (nd < 780) {
      if (D.n) big_mul(&D, 10, d); else big_set(&D, d);
      nd++;
      if (topd < 19) { top = top * 10 + d; topd++; }
    } else { e++; if (d) sticky = 1; }
  }
  if (!any) { if (end) *end = (char *)s; return 0; }
  if ((*p | 32) == 'e') {
    const char *q = p + 1;
    int en = 0, x = 0;
    if (*q == '+' || *q == '-') en = *q++ == '-';
    if (isdigit((unsigned char)*q)) {
      while (isdigit((unsigned char)*q)) { if (x < 100000) x = x * 10 + *q - '0'; q++; }
      e += en ? -x : x;
      p = q;
    }
  }
  if (end) *end = (char *)p;
  if (!nd) return neg ? -0.0 : 0.0;
  if (sticky) { big_mul(&D, 10, 1); e--; }
  double v;
  if (nd <= 15 && e >= -22 && e <= 22) {
    v = e < 0 ? (double)top / p10[-e] : (double)top * p10[e];
    return neg ? -v : v;
  }
  if (nd + e > 310) { errno = ERANGE; return neg ? -HUGE_VAL : HUGE_VAL; }
  if (nd + e < -330) { errno = ERANGE; return neg ? -0.0 : 0.0; }
  int x = e + nd - topd;
  v = (double)top;
  while (x > 0) { int k = x > 22 ? 22 : x; v *= p10[k]; x -= k; }
  while (x < 0) { int k = x < -22 ? 22 : -x; v /= p10[k]; x += k; }
  unsigned long long u = to_bits(v);
  if (u >= 0x7FF0000000000000ull) u = 0x7FEFFFFFFFFFFFFFull;
  for (;;) {                       // step to the nearest double, ties to even
    int ex = u >> 52;
    unsigned long long m = u & 0xFFFFFFFFFFFFFull;
    if (ex) m |= 1ull << 52; else ex = 1;
    int k = ex - 1075;
    int c = dec_cmp(&D, e, 2 * m + 1, k - 1);
    if (c > 0 || (c == 0 && (m & 1))) {
      if (++u == 0x7FF0000000000000ull) { errno = ERANGE; break; }
      if (c == 0) break;
      continue;
    }
    if (!u) break;
    if (m == 1ull << 52 && ex > 1) c = dec_cmp(&D, e, 4 * m - 1, k - 2);  // gap below is half
    else c = dec_cmp(&D, e, 2 * m - 1, k - 1);
    if (c < 0 || (c == 0 && (m & 1))) { u--; if (c == 0) break; continue; }
    break;
  }
  v = from_bits(u);
  return neg ? -v : v;
}
float strtof(const char *s, char **e) { return (float)strtod(s, e); }
long double strtold(const char *s, char **e) { return strtod(s, e); }

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
div_t div(int a, int b) { div_t r; r.quot = a / b; r.rem = a % b; return r; }
ldiv_t ldiv(long a, long b) { ldiv_t r; r.quot = a / b; r.rem = a % b; return r; }

static unsigned long long seed = 1;
void srand(unsigned s) { seed = s; }
int rand(void) { seed = seed * 6364136223846793005ull + 1; return (int)(seed >> 33); }

static void msort(char *a, char *t, size_t n, size_t w, int (*cmp)(const void *, const void *)) {
  if (n < 2) return;
  size_t h = n / 2;
  msort(a, t, h, w, cmp);
  msort(a + h * w, t, n - h, w, cmp);
  if (cmp(a + (h - 1) * w, a + h * w) <= 0) return;
  memcpy(t, a, h * w);
  char *l = t, *le = t + h * w, *r = a + h * w, *re = a + n * w, *o = a;
  while (l < le && r < re) {
    if (cmp(l, r) <= 0) { memcpy(o, l, w); l += w; } else { memcpy(o, r, w); r += w; }
    o += w;
  }
  memcpy(o, l, le - l);
}
void qsort(void *a, size_t n, size_t w, int (*cmp)(const void *, const void *)) {
  if (n < 2) return;
  char *t = malloc(n / 2 * w + w);
  if (!t) abort();
  msort(a, t, n, w, cmp);
  free(t);
}
void *bsearch(const void *key, const void *base, size_t n, size_t w, int (*cmp)(const void *, const void *)) {
  const char *b = base;
  while (n) {
    const char *m = b + n / 2 * w;
    int c = cmp(key, m);
    if (!c) return (void *)m;
    if (c > 0) { b = m + w; n -= n / 2 + 1; } else n /= 2;
  }
  return NULL;
}
char *getenv(const char *name) { return !strcmp(name, "HOME") ? "/home" : NULL; }
int system(const char *cmd) { return cmd ? -1 : 0; }
void (*signal(int sig, void (*f)(int)))(int) { return SIG_DFL; }
char *setlocale(int cat, const char *loc) { return !loc || !*loc || !strcmp(loc, "C") ? "C" : NULL; }
struct lconv *localeconv(void) { static struct lconv l = {"."}; return &l; }

// sin, cos, exp, log, pow and friends are left undefined here, which makes them
// imports that the host answers with its own Math functions.
double sqrt(double x) { return __builtin_sqrt(x); }
double floor(double x) { return __builtin_floor(x); }
double ceil(double x) { return __builtin_ceil(x); }
double trunc(double x) { return __builtin_trunc(x); }
double rint(double x) { return __builtin_rint(x); }
double nearbyint(double x) { return __builtin_rint(x); }
double fabs(double x) { return __builtin_fabs(x); }
double copysign(double x, double y) { return __builtin_copysign(x, y); }
double round(double x) { double t = __builtin_trunc(x); return __builtin_fabs(x - t) >= 0.5 ? t + __builtin_copysign(1.0, x) : t; }
double fmin(double x, double y) { return x != x ? y : y != y ? x : x < y ? x : y; }
double fmax(double x, double y) { return x != x ? y : y != y ? x : x > y ? x : y; }
long lround(double x) { return (long)round(x); }
long long llround(double x) { return (long long)round(x); }
long lrint(double x) { return (long)__builtin_rint(x); }
double frexp(double x, int *e) {
  unsigned long long u = to_bits(x);
  int k = u >> 52 & 2047;
  *e = 0;
  if (x == 0 || k == 2047) return x;
  if (!k) { x = frexp(x * 18446744073709551616.0, e); *e -= 64; return x; }
  *e = k - 1022;
  return from_bits((u & ~(2047ull << 52)) | 1022ull << 52);
}
double ldexp(double x, int e) {
  while (e > 1023) { x *= 0x1p1023; e -= 1023; if (isinf(x)) return x; }
  while (e < -1022) { x *= 0x1p-969; e += 969; if (x == 0) return x; }
  return x * from_bits((unsigned long long)(e + 1023) << 52);
}
double scalbn(double x, int e) { return ldexp(x, e); }
double modf(double x, double *i) { *i = __builtin_trunc(x); return isinf(x) ? __builtin_copysign(0.0, x) : __builtin_copysign(x - *i, x); }
float sinf(float x) { return sin(x); }
float cosf(float x) { return cos(x); }
float tanf(float x) { return tan(x); }
float atan2f(float y, float x) { return atan2(y, x); }
float sqrtf(float x) { return __builtin_sqrt(x); }
float fabsf(float x) { return __builtin_fabs(x); }
float floorf(float x) { return __builtin_floor(x); }
float ceilf(float x) { return __builtin_ceil(x); }
float roundf(float x) { return round(x); }
float powf(float x, float y) { return pow(x, y); }
float expf(float x) { return exp(x); }
float logf(float x) { return log(x); }
float fmodf(float x, float y) { return fmod(x, y); }
