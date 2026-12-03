// security.mac.sandbox.sentinel is a string of ".sb-" and 8 lower-case hex digits, the same on every read
// (observed on macOS 26.7.3), and sysctlnametomib() knows the name.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

int main(void) {
  char a[64] = {0}, b[64] = {0};
  size_t la = sizeof(a), lb = sizeof(b);
  int mib[8];
  size_t miblen = 8;

  if (sysctlbyname("security.mac.sandbox.sentinel", a, &la, NULL, 0) != 0) {
    fprintf(stderr, "sysctlbyname: errno %d\n", errno);
    return 1;
  }
  if (la != 13 || strlen(a) != 12 || strncmp(a, ".sb-", 4) != 0) {
    fprintf(stderr, "unexpected value '%s' (length %zu)\n", a, la);
    return 1;
  }
  for (int i = 4; i < 12; i++) {
    if (!((a[i] >= '0' && a[i] <= '9') || (a[i] >= 'a' && a[i] <= 'f'))) {
      fprintf(stderr, "not hex: '%s'\n", a);
      return 1;
    }
  }
  if (sysctlbyname("security.mac.sandbox.sentinel", b, &lb, NULL, 0) != 0 || strcmp(a, b) != 0) {
    fprintf(stderr, "second read differs: '%s' '%s'\n", a, b);
    return 1;
  }
  if (sysctlnametomib("security.mac.sandbox.sentinel", mib, &miblen) != 0) {
    fprintf(stderr, "sysctlnametomib: errno %d\n", errno);
    return 1;
  }
  puts("ok");
  return 0;
}
