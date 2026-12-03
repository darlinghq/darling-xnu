// A symbolic link made by a Darwin program with an absolute target under /Volumes/SystemRoot (the host's root as seen
// in Darling's prefix) opens the same file as that target path, also when the link itself lies outside the prefix.
// Run it in Darling; the host directory is a fresh one under the host's /tmp.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "line %d: %s errno=%d\n", __LINE__, #x, errno);          \
      return 1;                                                                \
    }                                                                          \
  } while (0)

int main(void) {
  char dir[] = "/Volumes/SystemRoot/tmp/vchroot-symlink-XXXXXX";
  char target[256], link[256], dlink[256], sub[256], inner[256], viaLink[256], buf[8];
  int fd;

  if (access("/Volumes/SystemRoot/tmp", F_OK) != 0) {
    puts("skipped: not running in Darling");
    return 0;
  }
  CHECK(mkdtemp(dir) != NULL);
  snprintf(target, sizeof(target), "%s/target", dir);
  snprintf(link, sizeof(link), "%s/link", dir);
  snprintf(sub, sizeof(sub), "%s/sub", dir);
  snprintf(dlink, sizeof(dlink), "%s/dlink", dir);
  snprintf(inner, sizeof(inner), "%s/inside", sub);
  snprintf(viaLink, sizeof(viaLink), "%s/inside", dlink);

  fd = open(target, O_CREAT | O_WRONLY, 0600);
  CHECK(fd >= 0 && write(fd, "hello", 5) == 5);
  close(fd);
  CHECK(symlink(target, link) == 0);
  fd = open(link, O_RDONLY);
  CHECK(fd >= 0);
  CHECK(read(fd, buf, sizeof(buf)) == 5 && memcmp(buf, "hello", 5) == 0);
  close(fd);

  CHECK(mkdir(sub, 0700) == 0 && symlink(sub, dlink) == 0);
  fd = open(viaLink, O_CREAT | O_WRONLY, 0600);
  CHECK(fd >= 0);
  close(fd);
  CHECK(access(inner, F_OK) == 0);

  unlink(inner); unlink(dlink); rmdir(sub); unlink(link); unlink(target); rmdir(dir);
  puts("ok");
  return 0;
}
