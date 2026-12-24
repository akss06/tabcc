// tabcc: a small C99 compiler and linker that writes WebAssembly directly.
#ifndef TABCC_H
#define TABCC_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef unsigned char u8;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;

typedef struct Ident Ident;
typedef struct Tok Tok;
typedef struct File File;
typedef struct Macro Macro;
typedef struct Hide Hide;
typedef struct Type Type;
typedef struct Field Field;
typedef struct Sym Sym;
typedef struct Glob Glob;
typedef struct Node Node;
typedef struct Block Block;
typedef struct Reloc Reloc;
typedef struct Sig Sig;

// ---------------------------------------------------------------- util
void *alloc(int size);          // zeroed arena memory, never freed
void *grow(void *p, int *cap, int need, int elem);
char *save(const char *s, int n);
void fatal(const char *fmt, ...);
void error_at(Tok *t, const char *fmt, ...);
void warn_at(Tok *t, const char *fmt, ...);

typedef struct { u8 *p; int n, cap; } Buf;
void b_byte(Buf *b, int c);
void b_bytes(Buf *b, const void *p, int n);
void b_u32(Buf *b, u32 v);      // unsigned LEB128
void b_i64(Buf *b, i64 v);      // signed LEB128
void b_str(Buf *b, const char *s, int n);

// ---------------------------------------------------------------- tokens
struct Ident {
  Ident *hnext;
  char *name;
  int len;
  u32 hash;
  int kw;           // keyword code, or 0
  Macro *macro;
  Sym *sym;         // innermost ordinary binding
  Sym *tag;         // innermost struct/union/enum tag
  Glob *glob;       // external-linkage object
};

struct File {
  File *next;
  char *path;
  char *text;
  Tok *toks;
  int once;
};

enum { T_EOF, T_ID, T_NUM, T_STR, T_CHR, T_PUNCT };

struct Tok {
  u8 kind, bol, sp, noexp;
  int op;           // punctuator code
  int line, len;
  char *s;
  Ident *id;
  File *file;
  Tok *next;
  Hide *hide;
};

enum {              // multi-character punctuators; single ones are their char
  P_ELL = 256, P_ARROW, P_INC, P_DEC, P_SHL, P_SHR, P_LE, P_GE, P_EQ, P_NE,
  P_ANDAND, P_OROR, P_MULEQ, P_DIVEQ, P_MODEQ, P_ADDEQ, P_SUBEQ, P_SHLEQ,
  P_SHREQ, P_ANDEQ, P_XOREQ, P_OREQ, P_PASTE
};

enum {
  K_AUTO = 1, K_BREAK, K_CASE, K_CHAR, K_CONST, K_CONTINUE, K_DEFAULT, K_DO,
  K_DOUBLE, K_ELSE, K_ENUM, K_EXTERN, K_FLOAT, K_FOR, K_GOTO, K_IF, K_INLINE,
  K_INT, K_LONG, K_REGISTER, K_RESTRICT, K_RETURN, K_SHORT, K_SIGNED,
  K_SIZEOF, K_STATIC, K_STRUCT, K_SWITCH, K_TYPEDEF, K_UNION, K_UNSIGNED,
  K_VOID, K_VOLATILE, K_WHILE, K_BOOL, K_ALIGNOF, K_ALIGNAS, K_GENERIC,
  K_STATIC_ASSERT, K_NORETURN, K_TYPEOF, K_ATTRIBUTE, K_EXTENSION, K_ASM,
  K_BUILTIN
};

Ident *intern(const char *s, int n);
Ident *intern0(const char *s);
char *tok_text(Tok *t);
Tok *tokenize(File *f);
File *open_file(const char *path);
void lex_init(void);
void pp_reset_macros(void);

void pp_init(void);
void pp_start(File *f);
Tok *pp_next(void);
void pp_define(const char *name, const char *body);
void pp_undef(const char *name);
void pp_add_include(const char *dir);
extern int stat_lines, stat_files;

// ---------------------------------------------------------------- types
enum {
  TVOID, TBOOL, TCHAR, TSCHAR, TUCHAR, TSHORT, TUSHORT, TINT, TUINT, TLONG,
  TULONG, TLLONG, TULLONG, TFLOAT, TDOUBLE, TLDOUBLE, TPTR, TARRAY, TFUNC,
  TSTRUCT
};

struct Type {
  int kind, size, align;
  int uns;          // unsigned integer
  Type *base;       // pointee, element or return type
  int len;          // array length, -1 when unknown
  Type **params;
  int nparams, variadic, oldstyle;
  Field *fields;
  int is_union, complete, flex, is_enum;
  Ident **pnames;
  Type *ptr;        // cached pointer-to-this
  Ident *tag;
};

struct Field {
  Field *next;
  Ident *id;        // NULL for anonymous members
  Type *ty;
  int off;
  int bitoff, bitw; // bitw is 0 for ordinary fields
};

enum { S_VAR, S_GLOB, S_TYPEDEF, S_ENUM, S_TAG };

struct Sym {
  Sym *prev;        // shadowed binding of the same identifier
  Sym *snext;       // next symbol in the same scope
  Ident *id;
  int kind, depth;
  Type *ty;
  Glob *g;
  i64 ival;
  int addr_taken;   // locals: must live in memory
  int slot;         // wasm local index, or -1
  int off;          // frame offset, or -1
};

// ---------------------------------------------------------------- link units
enum { R_CALL, R_ADDR, R_EPILOGUE };
struct Reloc { int off; int kind; Glob *g; int add; int sig; };

struct Glob {
  Glob *next;
  Ident *id;
  char *name;
  Type *ty;
  Tok *tok;
  int is_func, is_static, defined, weak, exported, rodata;
  // data
  int size, align;
  u8 *data;         // NULL while all zero
  // code
  Buf code, locals;
  int sig, frame;
  Reloc *rel; int nrel, crel;
  // layout
  int live, addr, index, slot;
};

struct Sig { u8 *s; int np; int ret; };   // value types, ret 0 when none
int canon_sig(int s);
int sig_intern(u8 *params, int np, int ret);
extern Sig *sigs; extern int nsigs;
extern Glob *globs, **globs_tail;
Glob *new_glob(Ident *id, const char *name);
void add_reloc(Glob *g, int off, int kind, Glob *target, int add, int sig);

// ---------------------------------------------------------------- expressions
enum {
  N_NUM, N_FNUM, N_LVAR, N_LADDR, N_GADDR, N_DEREF, N_BITF,
  N_ADD, N_SUB, N_MUL, N_DIV, N_MOD, N_AND, N_OR, N_XOR, N_SHL, N_SHR,
  N_EQ, N_NE, N_LT, N_LE, N_GT, N_GE,
  N_NEG, N_BNOT, N_NOT, N_ANDAND, N_OROR, N_COND, N_COMMA,
  N_ASSIGN, N_ASGOP, N_POSTOP, N_CAST, N_CALL, N_SADDR,
  N_ZERO, N_COPY, N_BUILTIN
};

struct Node {
  int op, sub;
  Type *ty;
  Node *l, *r, *c;
  Node *next;       // argument or statement list
  Sym *sym;
  Glob *g;
  Field *f;
  Type *cty;        // computation type of a compound assignment
  i64 ival;
  double fval;
};

enum { B_ALLOCA, B_SQRT, B_FLOOR, B_CEIL, B_TRUNC, B_NEAREST, B_FABS, B_COPYSIGN,
       B_CLZ, B_CTZ, B_POPCNT, B_CLZLL, B_CTZLL, B_POPCNTLL, B_TRAP, B_MEMSIZE,
       B_MEMGROW };

// ---------------------------------------------------------------- control flow
enum { J_NONE, J_JMP, J_BR, J_SWITCH, J_RET };

struct Block {
  Block *next;      // allocation order
  Node *first, *last;
  int term;
  Node *cond;       // branch condition, switch index or return value
  Block *t, *f;     // targets; f doubles as the switch default
  Block **tab; int ntab;
  // analysis
  int rpo, state, iter, merge, loop, fwd;
  Block *idom, *child, *sib;
};

void parse_unit(void);
void gen_function(Glob *g, Type *fty, Sym **params, int nparams, Sym *sret,
                  Sym *va, Block *entry, Block *all, int nblocks);
int func_sig(Type *fty);
int valtype(Type *t);
Sym *new_temp(Type *ty);
Block *new_block(void);
Node *mk(int op, Type *ty, Node *l, Node *r);
Node *mknum(Type *ty, i64 v);
extern Type *ty_int, *ty_uint, *ty_llong;
Node *ternary_rest(Node *l);
extern int stat_funcs, stat_irreducible;

void link_output(Buf *out, int stack_size);
#endif
