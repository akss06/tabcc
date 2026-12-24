// Anything goes here: it is compiled in this tab and run on the spot.
#include <stdio.h>
#include <math.h>

struct point { double x, y; };

static int escape(struct point c, int limit) {
  struct point z = {0, 0};
  int n = 0;
  while (z.x * z.x + z.y * z.y < 4 && n < limit) {
    struct point t = {z.x * z.x - z.y * z.y + c.x, 2 * z.x * z.y + c.y};
    z = t;
    n++;
  }
  return n;
}

int main(void) {
  const char *shade = " .:-=+*#%@";
  for (int row = 0; row < 24; row++) {
    for (int col = 0; col < 72; col++) {
      struct point c = {col / 72.0 * 3.2 - 2.3, row / 24.0 * 2.4 - 1.2};
      int n = escape(c, 200);
      putchar(n == 200 ? '@' : shade[(int)(log(n + 1) * 2) % 10]);
    }
    putchar('\n');
  }
  printf("\npi is about %.15f\n", 4 * atan(1));
  return 0;
}
