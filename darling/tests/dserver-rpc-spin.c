// Copyright (C) 2026 Lubos Dolezel
// How a thread waits for darlingserver's replies, observed through its voluntary context switches (a thread that
// sleeps for a reply switches once; one that catches the reply while it looks for it does not switch):
// - back to back: 20000 semaphore_signal calls in a row; the thread looks for the replies and catches nearly all of
//   them, so it switches for fewer than half of the calls;
// - isolated: 300 calls 2 ms apart; the thread sleeps for each reply at once (the server had to be woken for the
//   call, so looking would only burn CPU), so it switches for the call and for the usleep in between, two per round.
// With DARLING_RPC_SPIN=0 in the environment the thread never looks: run with "off" as the argument to check that
// it then switches for every back-to-back call.
// The server half of the spin is checked by darlingserver's tests/server-spin.sh, which runs this program with
// "burst <n>" and "isolated <n>" (only the calls, no checks).
// Usage: dserver-rpc-spin [off | burst <n> | isolated <n>]
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

static semaphore_t sem;

static long voluntary_switches(void) {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_nvcsw;
}

static double burst(int n) {
  long before = voluntary_switches();
  for (int i = 0; i < n; i++)
    semaphore_signal(sem);
  return (double)(voluntary_switches() - before) / n;
}

static double isolated(int n) {
  long before = voluntary_switches();
  for (int i = 0; i < n; i++) {
    usleep(2000);
    semaphore_signal(sem);
  }
  return (double)(voluntary_switches() - before) / n;
}

int main(int argc, char** argv) {
  semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0);

  if (argc > 2 && strcmp(argv[1], "burst") == 0) {
    burst(atoi(argv[2]));
    return 0;
  }
  if (argc > 2 && strcmp(argv[1], "isolated") == 0) {
    isolated(atoi(argv[2]));
    return 0;
  }

  int failed = 0;
  const int off = argc > 1 && strcmp(argv[1], "off") == 0;

  // let the thread settle: its first calls come after the program's start-up
  burst(1000);
  double b = burst(20000);
  if (off) {
    printf("%s: back to back, looking turned off: %.3f switches per call (expected about 1)\n",
           b >= 0.9 ? "PASS" : "FAIL", b);
    failed |= b < 0.9;
  } else {
    printf("%s: back to back: %.3f switches per call (expected under 0.5)\n", b < 0.5 ? "PASS" : "FAIL", b);
    failed |= b >= 0.5;
    double s = isolated(300);
    printf("%s: isolated: %.3f switches per round (expected about 2)\n", s >= 1.8 ? "PASS" : "FAIL", s);
    failed |= s < 1.8;
  }
  return failed;
}
