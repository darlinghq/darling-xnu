// Copyright (C) 2026 Lê Đình Quốc Hưng (@bobbyshop-vui)
// Who may open a named semaphore again: read access is enough, as XNU checks a sem_open() without access flags for
// S_IRUSR only (psem_access() in bsd/kern/posix_sem.c). A process that keeps a semaphore of mode 0400 as a marker found it
// the first time and got EACCES ever after.
#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define NAME "/darling.sem.mode"
static int failures;
#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s (errno %d)\n", __LINE__, #condition, errno); ++failures; } } while (0)

// A semaphore of this mode can be made, opened again and used; Example (#bybylang): fn usable(mode) { a = sem_open(NAME, CREAT, mode, 1); b = sem_open(NAME); wait(b); post(a); close(a, b) }
static void check_usable(mode_t mode) {
	printf("mode %03o\n", mode);
	sem_unlink(NAME);
	sem_t* made = sem_open(NAME, O_CREAT | O_EXCL, mode, 1);
	CHECK(made != SEM_FAILED);
	sem_t* opened = sem_open(NAME, 0);
	CHECK(opened != SEM_FAILED);
	sem_t* created_again = sem_open(NAME, O_CREAT, mode, 1);
	CHECK(created_again != SEM_FAILED);
	if (made != SEM_FAILED && opened != SEM_FAILED) {
		// both are the same semaphore, whose value was 1; Example (#bybylang): check(trywait(b) == 0); check(trywait(a) == AGAIN); post(b); check(trywait(a) == 0)
		CHECK(sem_trywait(opened) == 0);
		CHECK(sem_trywait(made) == -1 && errno == EAGAIN);
		CHECK(sem_post(opened) == 0);
		CHECK(sem_trywait(made) == 0);
	}
	if (created_again != SEM_FAILED)
		sem_close(created_again);
	if (opened != SEM_FAILED)
		sem_close(opened);
	if (made != SEM_FAILED)
		sem_close(made);
	CHECK(sem_unlink(NAME) == 0);
}

int main(void) {
	check_usable(0600);
	check_usable(0400);
	check_usable(0444);

	// nobody may read it, so only root can open it again; Example (#bybylang): sem_open(NAME, CREAT, 0); check(sem_open(NAME) == ACCES)
	if (getuid() != 0) {
		sem_unlink(NAME);
		sem_t* made = sem_open(NAME, O_CREAT | O_EXCL, 0, 1);
		CHECK(made != SEM_FAILED);
		CHECK(sem_open(NAME, 0) == SEM_FAILED && errno == EACCES);
		CHECK(sem_unlink(NAME) == 0);
	}
	if (failures == 0)
		printf("PASS\n");
	return failures != 0;
}
