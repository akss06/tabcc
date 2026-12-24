// Command line driver.
#include "tabcc.h"
#include <time.h>

extern int stat_live, stat_code, stat_data, quiet;

static int ms(void) { return (int)(clock() * 1000.0 / CLOCKS_PER_SEC); }

int main(int argc, char **argv) {
  char *out = "a.wasm";
  int stack = 1 << 20, stats = 0, nin = 0, t0 = ms();
  char **in = alloc(argc * sizeof(char *));
  lex_init();
  pp_init();
  for (int i = 1; i < argc; i++) {
    char *a = argv[i];
    if (a[0] != '-') { in[nin++] = a; continue; }
    char *v = a + 2;
    if (strchr("oIDU", a[1]) && a[1] && !*v) { if (++i >= argc) fatal("%s needs an argument", a); v = argv[i]; }
    if (a[1] == 'o') out = v;
    else if (a[1] == 'I') pp_add_include(v);
    else if (a[1] == 'D') {
      char *eq = strchr(v, '=');
      if (eq) pp_define(save(v, eq - v), eq + 1); else pp_define(v, "1");
    } else if (a[1] == 'U') pp_undef(v);
    else if (!strncmp(a, "-stack=", 7)) stack = atoi(a + 7);
    else if (!strcmp(a, "-stats")) stats = 1;
    else if (!strcmp(a, "-w")) quiet = 1;
    else fatal("unknown option %s", a);
  }
  if (!nin) {
    fprintf(stderr, "usage: tabcc [-o out.wasm] [-I dir] [-D name[=value]] [-stack=bytes] [-stats] [-w] files.c\n");
    return 1;
  }
  for (int i = 0; i < nin; i++) {
    File *f = open_file(in[i]);
    if (!f) fatal("cannot open %s", in[i]);
    pp_start(f);
    parse_unit();
  }
  int t1 = ms();
  Buf b = {0, 0, 0};
  link_output(&b, stack);
  int t2 = ms();
  FILE *f = fopen(out, "wb");
  if (!f || (int)fwrite(b.p, 1, b.n, f) != b.n) fatal("cannot write %s", out);
  fclose(f);
  if (stats) {
    printf("%d files, %d lines, %d functions compiled, %d linked\n", stat_files, stat_lines, stat_funcs, stat_live);
    printf("%d bytes of code, %d of data, %d in the module\n", stat_code, stat_data, b.n);
    if (stat_irreducible) printf("%d functions with irreducible control flow\n", stat_irreducible);
    printf("compile %d ms, link %d ms\n", t1 - t0, t2 - t1);
  }
  return 0;
}
