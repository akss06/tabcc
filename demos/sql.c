// A tiny shell over an in-memory SQLite database: runs the SQL on stdin.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sqlite3.h"

// The amalgamation is built with SQLITE_OS_OTHER, so it needs a VFS. Every
// database here lives in memory; only randomness and time are ever asked for.
static int vfsOpen(sqlite3_vfs *v, const char *n, sqlite3_file *f, int fl, int *o) { return SQLITE_CANTOPEN; }
static int vfsDelete(sqlite3_vfs *v, const char *n, int d) { return SQLITE_OK; }
static int vfsAccess(sqlite3_vfs *v, const char *n, int fl, int *r) { *r = 0; return SQLITE_OK; }
static int vfsPath(sqlite3_vfs *v, const char *n, int c, char *o) { sqlite3_snprintf(c, o, "%s", n); return SQLITE_OK; }
static int vfsRandom(sqlite3_vfs *v, int n, char *o) { for (int i = 0; i < n; i++) o[i] = rand(); return n; }
static int vfsSleep(sqlite3_vfs *v, int us) { return us; }
double __host_now(void);
static int vfsTime(sqlite3_vfs *v, double *t) { *t = __host_now() / 86400000.0 + 2440587.5; return SQLITE_OK; }
int sqlite3_os_init(void) {
  static sqlite3_vfs v = {1, sizeof(sqlite3_file), 512, 0, "none", 0, vfsOpen, vfsDelete, vfsAccess, vfsPath,
                          0, 0, 0, 0, vfsRandom, vfsSleep, vfsTime};
  return sqlite3_vfs_register(&v, 1);
}
int sqlite3_os_end(void) { return SQLITE_OK; }

int main(void) {
  static char sql[1 << 20];
  int n = fread(sql, 1, sizeof sql - 1, stdin);
  sqlite3 *db;
  sqlite3_stmt *st;
  const char *p = sql;
  sql[n] = 0;
  printf("SQLite %s\n", sqlite3_libversion());
  if (sqlite3_open(":memory:", &db)) { printf("open: %s\n", sqlite3_errmsg(db)); return 1; }
  while (*p) {
    if (sqlite3_prepare_v2(db, p, -1, &st, &p) != SQLITE_OK) { printf("error: %s\n", sqlite3_errmsg(db)); return 1; }
    if (!st) continue;
    int cols = sqlite3_column_count(st), rows = 0, rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
      if (!rows++) { for (int i = 0; i < cols; i++) printf("%s%s", i ? " | " : "", sqlite3_column_name(st, i)); printf("\n"); }
      for (int i = 0; i < cols; i++) { const char *t = (const char *)sqlite3_column_text(st, i); printf("%s%s", i ? " | " : "", t ? t : "NULL"); }
      printf("\n");
    }
    if (rows) printf("\n");
    if (rc != SQLITE_DONE) { printf("error: %s\n", sqlite3_errmsg(db)); return 1; }
    sqlite3_finalize(st);
  }
  return 0;
}
