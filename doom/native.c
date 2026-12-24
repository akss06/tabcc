// Headless native driver, to compare tabcc's DOOM with GCC's frame by frame.
#include <stdio.h>
#include <setjmp.h>
#include <stdlib.h>
static jmp_buf ready;
static unsigned h = 2166136261u; static int n, step = 100, dump = -1;   // STEP and DUMP in the environment
void js_present(unsigned char *s, unsigned char *p) {
  for (int i = 0; i < 64000; i++) h = (h ^ s[i]) * 16777619u;
  for (int i = 0; i < 768; i++) h = (h ^ p[i]) * 16777619u;
  if (++n % step == 0) printf("frame %d %08x\n", n, h);
  if (step == 1) h = 2166136261u;                 // then every frame stands alone
  if (n == dump) { FILE *f = fopen("native.raw", "wb"); fwrite(s, 1, 64000, f); fclose(f); }
}
void js_ready(void) { longjmp(ready, 1); }
int doom_main(int, char **);
void doom_frame(void);
int main(int argc, char **argv) {
  if (getenv("STEP")) step = atoi(getenv("STEP"));
  if (getenv("DUMP")) dump = atoi(getenv("DUMP"));
  if (!setjmp(ready)) doom_main(argc, argv);
  for (;;) doom_frame();
}
