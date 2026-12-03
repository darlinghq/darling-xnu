// The size probe of a KERN_PROC sysctl (no buffer) has KERN_PROCSLOP, five struct kinfo_proc, of headroom beyond
// what a fetch then returns, whatever the selector, so a process created between probe and fetch does not make the
// fetch fail (observed on macOS 26.7.3 and 10.14.4: a probe for one process is 6 structures).
#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <unistd.h>

int main(void) {
  struct { const char *name; int what; int arg; } cases[] = {
    {"ALL", KERN_PROC_ALL, 0}, {"PID", KERN_PROC_PID, getpid()}, {"PGRP", KERN_PROC_PGRP, getpgrp()},
    {"UID", KERN_PROC_UID, (int)getuid()}, {"RUID", KERN_PROC_RUID, (int)getuid()},
  };
  int failed = 0;

  for (int i = 0; i < 5; i++) {
    int mib[4] = {CTL_KERN, KERN_PROC, cases[i].what, cases[i].arg};
    u_int miblen = cases[i].what == KERN_PROC_ALL ? 3 : 4;
    size_t probe = 0;

    if (sysctl(mib, miblen, NULL, &probe, NULL, 0) != 0) {
      fprintf(stderr, "%s: probe failed\n", cases[i].name);
      failed = 1;
      continue;
    }
    size_t cap = probe + 16 * sizeof(struct kinfo_proc), got = cap;
    void *buf = malloc(cap);
    if (sysctl(mib, miblen, buf, &got, NULL, 0) != 0) {
      fprintf(stderr, "%s: fetch failed\n", cases[i].name);
      failed = 1;
      free(buf);
      continue;
    }
    free(buf);
    size_t ps = probe / sizeof(struct kinfo_proc), gs = got / sizeof(struct kinfo_proc);
    // one process may have gone or arrived between the calls
    if (probe % sizeof(struct kinfo_proc) != 0 || ps + 1 < gs + 5) {
      fprintf(stderr, "%s: probe is %zu structures, the fetch returned %zu\n", cases[i].name, ps, gs);
      failed = 1;
    }
  }
  if (!failed)
    puts("ok");
  return failed;
}
