/* LD_PRELOAD: file calls below $SLOW_ROOT take as many milliseconds as $SLOW_FILE says, like on a card
 * that swupdate keeps busy. Every delayed call is appended to $SLOW_FILE.log. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define REAL(name) ((__typeof__(&name))dlsym(RTLD_NEXT, #name))

static void wait_for_disk(const char* call, const char* path) {
  const char *root = getenv("SLOW_ROOT"), *file = getenv("SLOW_FILE");
  if (!root || !file || (path && strncmp(path, root, strlen(root)) != 0)) return;
  char b[64] = "";
  int fd = REAL(open)(file, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  ssize_t n = read(fd, b, sizeof b - 1);
  close(fd);
  int ms = n > 0 ? atoi(b) : 0;
  if (ms <= 0) return;
  char log[4096], line[4200];
  snprintf(log, sizeof log, "%s.log", file);
  n = snprintf(line, sizeof line, "%s %s\n", call, path ? path : "");
  fd = REAL(open)(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  if (fd >= 0) { if (write(fd, line, (size_t)n) < 0) {} close(fd); }
  usleep((useconds_t)ms * 1000);
}

FILE* fopen(const char* p, const char* m) { wait_for_disk("fopen", p); return REAL(fopen)(p, m); }
FILE* fopen64(const char* p, const char* m) { wait_for_disk("fopen", p); return REAL(fopen64)(p, m); }
int access(const char* p, int m) { wait_for_disk("access", p); return REAL(access)(p, m); }
int stat(const char* p, struct stat* s) { wait_for_disk("stat", p); return REAL(stat)(p, s); }
int stat64(const char* p, struct stat64* s) { wait_for_disk("stat", p); return REAL(stat64)(p, s); }
int statvfs(const char* p, struct statvfs* s) { wait_for_disk("statvfs", p); return REAL(statvfs)(p, s); }
int statvfs64(const char* p, struct statvfs64* s) { wait_for_disk("statvfs", p); return REAL(statvfs64)(p, s); }
int unlink(const char* p) { wait_for_disk("unlink", p); return REAL(unlink)(p); }
int rename(const char* a, const char* b) { wait_for_disk("rename", a); return REAL(rename)(a, b); }
int fsync(int fd) { wait_for_disk("fsync", NULL); return REAL(fsync)(fd); }
void sync(void) { wait_for_disk("sync", NULL); REAL(sync)(); }
