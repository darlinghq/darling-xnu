// SYS_thread_selfcounts (186) is not documented. This pins what macOS 26.7.3 (x86_64) answers (QUIRK in
// thread_selfcounts.c): types 1 to 3 succeed and write zeros for at most 16 bytes, a null buffer is EFAULT and any
// other type is ENOTSUP. Not for macOS 10.14, which has no such call.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "line %d: %s errno=%d\n", __LINE__, #x, errno);          \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static long counts(int type, void *buf, unsigned long nbytes) {
  errno = 0;
  return syscall(186, type, buf, nbytes);
}

int main(void) {
  uint64_t buf[4];

  for (int type = 1; type <= 3; type++) {
    memset(buf, 0xAA, sizeof(buf));
    CHECK(counts(type, buf, 16) == 0);
    CHECK(buf[0] == 0 && buf[1] == 0 && buf[2] == 0xAAAAAAAAAAAAAAAAULL);
  }
  memset(buf, 0xAA, sizeof(buf));
  CHECK(counts(1, buf, 8) == 0);
  CHECK(buf[0] == 0 && buf[1] == 0xAAAAAAAAAAAAAAAAULL);
  memset(buf, 0xAA, sizeof(buf));
  CHECK(counts(1, buf, 32) == 0);
  CHECK(buf[0] == 0 && buf[1] == 0 && buf[2] == 0xAAAAAAAAAAAAAAAAULL);
  CHECK(counts(1, buf, 0) == 0);

  CHECK(counts(1, NULL, 16) == -1 && errno == EFAULT);
  CHECK(counts(0, buf, 16) == -1 && errno == ENOTSUP);
  CHECK(counts(-1, buf, 16) == -1 && errno == ENOTSUP);
  CHECK(counts(99, buf, 16) == -1 && errno == ENOTSUP);
  puts("ok");
  return 0;
}
