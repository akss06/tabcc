// malloc: boundary tags with segregated free lists.
#include <stdlib.h>
#include <string.h>

typedef struct Chunk { unsigned prev, size; struct Chunk *next, *back; } Chunk;
// size covers header and payload; bit 0: this chunk is in use, bit 1: so is the
// one before it. prev is only valid when the previous chunk is free.
#define HDR 8
#define MIN 24
#define SZ(c) ((c)->size & ~7u)
#define AT(c, n) ((Chunk *)((char *)(c) + (n)))

extern char __heap_base[];
static Chunk bins[96], *top;
static unsigned map[3];
static char *limit;

static int bin_of(unsigned n) {
  if (n < 256) return n >> 3;                       // 0..31, exact
  int k = 31 - __builtin_clz(n);                    // 8..31
  int b = 32 + (k - 8) * 4 + ((n >> (k - 2)) & 3);
  return b > 95 ? 95 : b;
}
static void put(Chunk *c, unsigned n) {
  int b = bin_of(n);
  c->size = n | 2;
  AT(c, n)->prev = n;
  AT(c, n)->size &= ~2u;
  c->next = bins[b].next; c->back = &bins[b];
  bins[b].next->back = c;
  bins[b].next = c;
  map[b >> 5] |= 1u << (b & 31);
}
static void take(Chunk *c) {
  c->next->back = c->back;
  c->back->next = c->next;
}
static int more(unsigned n) {                       // extend the top chunk
  if (!top) {
    for (int i = 0; i < 96; i++) bins[i].next = bins[i].back = &bins[i];
    if (__builtin_memory_grow(4) == -1) return 0;
    top = (Chunk *)__heap_base;
    limit = (char *)(__builtin_memory_size() << 16);
    top->size = (limit - (char *)top) | 2;
  }
  if (SZ(top) >= n + MIN) return 1;
  unsigned want = n + MIN - SZ(top), pages = (want + 65535) >> 16;
  unsigned step = (unsigned)limit >> 19;            // grow by an eighth at a time
  if (pages < step) pages = step;
  if (pages < 16) pages = 16;
  if (__builtin_memory_grow(pages) == -1) {
    pages = (want + 65535) >> 16;
    if (__builtin_memory_grow(pages) == -1) return 0;
  }
  limit += pages << 16;
  top->size += pages << 16;
  return 1;
}

void *malloc(size_t n) {
  if (n > 0x7FFFFF00) return NULL;
  n = (n + HDR + 7) & ~7u;
  if (n < MIN) n = MIN;
  if (top) {
    int b = bin_of(n);
    for (int w = b >> 5; w < 3; w++) {
      unsigned m = map[w];
      if (w == b >> 5) m &= -1u << (b & 31);
      while (m) {
        int i = w * 32 + __builtin_ctz(m);
        m &= m - 1;
        Chunk *h = &bins[i], *c = h->next;
        if (c == h) { map[w] &= ~(1u << (i & 31)); continue; }
        for (int tries = 0; c != h && SZ(c) < n && tries < 64; tries++) c = c->next;
        if (c == h || SZ(c) < n) continue;
        take(c);
        unsigned rest = SZ(c) - n;
        if (rest >= MIN) {
          c->size = n | 3;
          Chunk *r = AT(c, n);
          put(r, rest);
        } else { c->size |= 1; AT(c, SZ(c))->size |= 2; }
        return (char *)c + HDR;
      }
    }
  }
  if (!more(n)) return NULL;
  Chunk *c = top;
  unsigned rest = SZ(c) - n;
  c->size = n | 1 | (c->size & 2);
  top = AT(c, n);
  top->size = rest | 2;
  return (char *)c + HDR;
}

void free(void *p) {
  if (!p) return;
  Chunk *c = (Chunk *)((char *)p - HDR);
  unsigned n = SZ(c), prev_used = c->size & 2;
  Chunk *x = AT(c, n);
  if (!prev_used) { Chunk *q = (Chunk *)((char *)c - c->prev); take(q); n += c->prev; c = q; }
  if (x == top) { c->size = (n + SZ(top)) | 2; top = c; return; }
  if (!(x->size & 1)) { take(x); n += SZ(x); }
  put(c, n);
}

void *calloc(size_t n, size_t m) {
  if (m && n > 0x7FFFFF00 / m) return NULL;
  void *p = malloc(n * m);
  if (p) memset(p, 0, n * m);
  return p;
}

void *realloc(void *p, size_t n) {
  if (!p) return malloc(n);
  if (!n) { free(p); return NULL; }
  if (n > 0x7FFFFF00) return NULL;
  Chunk *c = (Chunk *)((char *)p - HDR);
  unsigned old = SZ(c), need = (n + HDR + 7) & ~7u;
  if (need < MIN) need = MIN;
  if (need <= old) return p;
  Chunk *x = AT(c, old);
  if (x == top && more(need - old)) {               // grow in place
    unsigned rest = SZ(top) - (need - old);
    c->size += need - old;
    top = AT(c, need);
    top->size = rest | 2;
    return p;
  }
  if (x != top && !(x->size & 1) && old + SZ(x) >= need) {
    take(x);
    c->size += SZ(x);
    AT(c, SZ(c))->size |= 2;
    return p;
  }
  void *q = malloc(n);
  if (!q) return NULL;
  memcpy(q, p, old - HDR);
  free(p);
  return q;
}
