// proc_pidinfo(PROC_PIDT_SHORTBSDINFO) reports PROC_FLAG_LP64 (<sys/proc_info.h>) in pbsi_flags for a 64-bit
// process and not for a 32-bit one; the kernel's P_LP64 bit is not what it carries.
#include <libproc.h>
#include <stdio.h>
#include <sys/proc_info.h>
#include <unistd.h>

int main(void) {
  struct proc_bsdshortinfo info;
  int n = proc_pidinfo(getpid(), PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof(info));

  if (n != (int)sizeof(info)) {
    fprintf(stderr, "proc_pidinfo returned %d\n", n);
    return 1;
  }
  int is64 = sizeof(void *) == 8;
  if (!!(info.pbsi_flags & PROC_FLAG_LP64) != is64) {
    fprintf(stderr, "flags 0x%x: PROC_FLAG_LP64 %s for a %d-bit process\n", info.pbsi_flags,
            is64 ? "missing" : "set", is64 ? 64 : 32);
    return 1;
  }
  if (is64 && (info.pbsi_flags & PROC_FLAG_INEXIT)) {
    fprintf(stderr, "flags 0x%x: PROC_FLAG_INEXIT set for a running process\n", info.pbsi_flags);
    return 1;
  }
  puts("ok");
  return 0;
}
