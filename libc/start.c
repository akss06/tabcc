// Program entry and time.
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

int __host_argc(void);
int __host_arg(int i, char *buf, int cap);   // returns the length
double __host_now(void);                     // milliseconds since 1970
double __host_clock(void);                   // milliseconds, monotonic
int main(int argc, char **argv);

void _start(void) {
  int n = __host_argc();
  char **v = malloc((n + 1) * sizeof(char *));
  for (int i = 0; i < n; i++) {
    int len = __host_arg(i, NULL, 0);
    v[i] = malloc(len + 1);
    __host_arg(i, v[i], len);
    v[i][len] = 0;
  }
  v[n] = NULL;
  exit(main(n, v));
}

time_t time(time_t *t) { time_t v = (time_t)(__host_now() / 1000); if (t) *t = v; return v; }
clock_t clock(void) { return (clock_t)(__host_clock() * 1000); }
double difftime(time_t a, time_t b) { return (double)a - (double)b; }
int gettimeofday(struct timeval *tv, struct timezone *tz) {
  double ms = __host_now();
  tv->tv_sec = (long)(ms / 1000);
  tv->tv_usec = (long)((ms - tv->tv_sec * 1000.0) * 1000);
  return 0;
}
unsigned sleep(unsigned s) { return 0; }
int usleep(unsigned us) { return 0; }

struct tm *gmtime(const time_t *t) {
  static struct tm r;
  long days = *t / 86400, sec = *t % 86400;
  if (sec < 0) { sec += 86400; days--; }
  r.tm_hour = sec / 3600; r.tm_min = sec / 60 % 60; r.tm_sec = sec % 60;
  r.tm_wday = ((days + 4) % 7 + 7) % 7;
  long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long y = yoe + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  r.tm_mday = doy - (153 * mp + 2) / 5 + 1;
  r.tm_mon = mp < 10 ? mp + 2 : mp - 10;
  if (r.tm_mon < 2) y++;
  r.tm_year = y - 1900;
  int leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
  static const short cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  r.tm_yday = cum[r.tm_mon] + r.tm_mday - 1 + (leap && r.tm_mon > 1);
  r.tm_isdst = 0;
  return &r;
}
struct tm *localtime(const time_t *t) { return gmtime(t); }
time_t mktime(struct tm *t) {
  long m = t->tm_mon, y = t->tm_year + 1900L + m / 12;
  m %= 12;
  if (m < 0) { m += 12; y--; }
  y -= m < 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = y - era * 400, doy = (153 * (m > 1 ? m - 2 : m + 10) + 2) / 5;
  long days = era * 146097 + (long)(yoe * 365 + yoe / 4 - yoe / 100 + doy) + t->tm_mday - 1 - 719468;
  time_t r = days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
  *t = *gmtime(&r);
  return r;
}
static const char *mn[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
static const char *wd[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
size_t strftime(char *s, size_t cap, const char *f, const struct tm *t) {
  size_t n = 0;
  char b[64];
  for (; *f; f++) {
    if (*f != '%') { b[0] = *f; b[1] = 0; }
    else switch (*++f) {
    case 'Y': sprintf(b, "%d", t->tm_year + 1900); break;
    case 'y': sprintf(b, "%02d", t->tm_year % 100); break;
    case 'm': sprintf(b, "%02d", t->tm_mon + 1); break;
    case 'd': sprintf(b, "%02d", t->tm_mday); break;
    case 'e': sprintf(b, "%2d", t->tm_mday); break;
    case 'H': sprintf(b, "%02d", t->tm_hour); break;
    case 'I': sprintf(b, "%02d", (t->tm_hour + 11) % 12 + 1); break;
    case 'M': sprintf(b, "%02d", t->tm_min); break;
    case 'S': sprintf(b, "%02d", t->tm_sec); break;
    case 'p': strcpy(b, t->tm_hour < 12 ? "AM" : "PM"); break;
    case 'j': sprintf(b, "%03d", t->tm_yday + 1); break;
    case 'w': sprintf(b, "%d", t->tm_wday); break;
    case 'a': sprintf(b, "%.3s", wd[t->tm_wday]); break;
    case 'A': strcpy(b, wd[t->tm_wday]); break;
    case 'b': case 'h': sprintf(b, "%.3s", mn[t->tm_mon]); break;
    case 'B': strcpy(b, mn[t->tm_mon]); break;
    case 'c': sprintf(b, "%.3s %.3s %2d %02d:%02d:%02d %d", wd[t->tm_wday], mn[t->tm_mon], t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, t->tm_year + 1900); break;
    case 'D': case 'x': sprintf(b, "%02d/%02d/%02d", t->tm_mon + 1, t->tm_mday, t->tm_year % 100); break;
    case 'F': sprintf(b, "%d-%02d-%02d", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday); break;
    case 'T': case 'X': sprintf(b, "%02d:%02d:%02d", t->tm_hour, t->tm_min, t->tm_sec); break;
    case 'R': sprintf(b, "%02d:%02d", t->tm_hour, t->tm_min); break;
    case 'Z': strcpy(b, "UTC"); break;
    case 'z': strcpy(b, "+0000"); break;
    case 'n': strcpy(b, "\n"); break;
    case 't': strcpy(b, "\t"); break;
    case '%': strcpy(b, "%"); break;
    default: b[0] = 0;
    }
    size_t k = strlen(b);
    if (n + k >= cap) return 0;
    memcpy(s + n, b, k);
    n += k;
  }
  s[n] = 0;
  return n;
}
char *asctime(const struct tm *t) { static char b[40]; strftime(b, 40, "%c\n", t); return b; }
char *ctime(const time_t *t) { return asctime(gmtime(t)); }
