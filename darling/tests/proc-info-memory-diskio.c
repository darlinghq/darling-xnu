// proc_pidinfo(PROC_PIDTASKINFO) reports the resident memory in bytes, like proc_pid_rusage(), and
// proc_pid_rusage() counts the bytes that a process writes to a disk.
// Run it in a directory on a real disk: Linux does not count writes to a tmpfs.
#include <fcntl.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <sys/resource.h>
#include <unistd.h>

#define SIZE (32 << 20)

int main(void) {
  char *memory = malloc(SIZE);
  if (!memory) return 1;
  memset(memory, 1, SIZE);

  struct proc_taskinfo task;
  struct rusage_info_v2 before, after;
  if (proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &task, sizeof(task)) != (int)sizeof(task) ||
      proc_pid_rusage(getpid(), RUSAGE_INFO_V2, (rusage_info_t *)&before)) {
    perror("proc_pidinfo or proc_pid_rusage");
    return 1;
  }
  int failed = 0;
  if (task.pti_resident_size < SIZE || task.pti_resident_size > before.ri_resident_size * 2) {
    fprintf(stderr, "resident size %llu, proc_pid_rusage says %llu\n", task.pti_resident_size, before.ri_resident_size);
    failed = 1;
  }

  char name[] = "proc-info-memory-diskio.XXXXXX";
  int fd = mkstemp(name);
  if (fd < 0) {
    perror("mkstemp");
    return 1;
  }
  unlink(name);
  if (write(fd, memory, SIZE) != SIZE || fsync(fd) || proc_pid_rusage(getpid(), RUSAGE_INFO_V2, (rusage_info_t *)&after)) {
    perror("write, fsync or proc_pid_rusage");
    return 1;
  }
  unsigned long long written = after.ri_diskio_byteswritten - before.ri_diskio_byteswritten;
  if (written < SIZE || written > SIZE * 4ull) {
    fprintf(stderr, "%d bytes written, %llu counted%s\n", SIZE, written, written ? "" : " (is this directory on a tmpfs?)");
    failed = 1;
  }
  puts(failed ? "FAILED" : "ok");
  return failed;
}
