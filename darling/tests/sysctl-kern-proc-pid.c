// Copyright (C) 2026 Lubos Dolezel
// KERN_PROC_PID returns exactly the entry KERN_PROC_ALL has for that pid (the same name, parent, process group,
// state, flags and credentials), one structure for a process that exists and none for one that does not, and
// kernel_task for pid 0 (as the listing has it).
// Usage: sysctl-kern-proc-pid [iterations]   (with iterations, also prints the mean time of one KERN_PROC_PID call)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int failed;

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failed = 1; } } while (0)

static struct kinfo_proc* proc_all(size_t* count) {
  int mib[3] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL};
  for (int attempt = 0; attempt < 5; attempt++) {
    size_t len = 0;
    if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0)
      return NULL;
    struct kinfo_proc* buf = malloc(len);
    if (sysctl(mib, 3, buf, &len, NULL, 0) == 0) {
      *count = len / sizeof(struct kinfo_proc);
      return buf;
    }
    free(buf);
  }
  return NULL;
}

// returns the number of structures KERN_PROC_PID gave, -1 on error
static int proc_pid(pid_t pid, struct kinfo_proc* out) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  size_t len = sizeof(*out);
  memset(out, 0, sizeof(*out));
  if (sysctl(mib, 4, out, &len, NULL, 0) != 0)
    return -1;
  return (int)(len / sizeof(struct kinfo_proc));
}

static void compare(const char* what, pid_t pid, const struct kinfo_proc* all, size_t n) {
  const struct kinfo_proc* expected = NULL;
  for (size_t i = 0; i < n; i++)
    if (all[i].kp_proc.p_pid == pid)
      expected = &all[i];
  struct kinfo_proc got;
  int count = proc_pid(pid, &got);
  if (expected == NULL) {
    CHECK(count == 0, "%s (pid %d): not in KERN_PROC_ALL, but KERN_PROC_PID gave %d entries", what, pid, count);
    return;
  }
  CHECK(count == 1, "%s (pid %d): KERN_PROC_PID gave %d entries", what, pid, count);
  if (count != 1)
    return;
  CHECK(got.kp_proc.p_pid == pid, "%s: p_pid %d", what, got.kp_proc.p_pid);
  CHECK(strcmp(got.kp_proc.p_comm, expected->kp_proc.p_comm) == 0, "%s: p_comm '%s', listing '%s'", what,
        got.kp_proc.p_comm, expected->kp_proc.p_comm);
  CHECK(got.kp_eproc.e_ppid == expected->kp_eproc.e_ppid, "%s: e_ppid %d, listing %d", what, got.kp_eproc.e_ppid,
        expected->kp_eproc.e_ppid);
  CHECK(got.kp_eproc.e_pgid == expected->kp_eproc.e_pgid, "%s: e_pgid %d, listing %d", what, got.kp_eproc.e_pgid,
        expected->kp_eproc.e_pgid);
  CHECK((got.kp_proc.p_flag & (P_LP64 | P_CONTROLT)) == (expected->kp_proc.p_flag & (P_LP64 | P_CONTROLT)),
        "%s: p_flag 0x%x, listing 0x%x", what, got.kp_proc.p_flag, expected->kp_proc.p_flag);
  CHECK(got.kp_eproc.e_ucred.cr_uid == expected->kp_eproc.e_ucred.cr_uid, "%s: uid %d, listing %d", what,
        got.kp_eproc.e_ucred.cr_uid, expected->kp_eproc.e_ucred.cr_uid);
  CHECK(got.kp_proc.p_starttime.tv_sec == expected->kp_proc.p_starttime.tv_sec,
        "%s: start time %ld, listing %ld", what, (long)got.kp_proc.p_starttime.tv_sec,
        (long)expected->kp_proc.p_starttime.tv_sec);
  printf("%s (pid %d): '%s' ppid %d\n", what, pid, got.kp_proc.p_comm, got.kp_eproc.e_ppid);
}

int main(int argc, char** argv) {
  size_t n = 0;
  struct kinfo_proc* all = proc_all(&n);
  CHECK(all != NULL && n > 1, "KERN_PROC_ALL failed");
  if (all == NULL)
    return 1;
  printf("KERN_PROC_ALL: %zu processes\n", n);

  compare("self", getpid(), all, n);
  compare("parent", getppid(), all, n);
  compare("launchd", 1, all, n);
  compare("kernel_task", 0, all, n);

  struct kinfo_proc got;
  CHECK(proc_pid(0, &got) == 1 && strcmp(got.kp_proc.p_comm, "kernel_task") == 0, "pid 0 is not kernel_task");
  CHECK(proc_pid(0x3ffffff0, &got) == 0, "a pid that does not exist gave an entry");
  CHECK(proc_pid(-5, &got) == 0, "a negative pid gave an entry");

  // the size probe of one process is one structure plus KERN_PROCSLOP's five
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
  size_t len = 0;
  CHECK(sysctl(mib, 4, NULL, &len, NULL, 0) == 0 && len == 6 * sizeof(struct kinfo_proc),
        "size probe for one process is %zu bytes", len);

  if (argc > 1) {
    int iterations = atoi(argv[1]);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < iterations; i++)
      proc_pid(getpid(), &got);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double us = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e3 / iterations;
    printf("TIME KERN_PROC_PID: %.1f us per call (%zu processes)\n", us, n);
  }

  free(all);
  printf(failed ? "FAIL\n" : "PASS\n");
  return failed;
}
