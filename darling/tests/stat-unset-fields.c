// CFLAGS: -O1 -Wno-deprecated-declarations
// stat, lstat and fstat fill the whole structure: fields without a value are 0, and nothing behind it is written.
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __x86_64__
// the entry points of programs built for 32-bit inodes, and the size and st_gen offset of their structure
extern int old_stat(const char*, void*) __asm("_stat");
extern int old_lstat(const char*, void*) __asm("_lstat");
extern int old_fstat(int, void*) __asm("_fstat");
enum { old_size = 120, old_generation = 96 };
#endif

static unsigned char buffer[256];
static int bad;

static void check(const char* name, int result, size_t generation, size_t size)
{
	int unset = 0, behind = 0;

	for (size_t i = generation; i < size; i++)
		unset |= buffer[i];
	for (size_t i = size; i < sizeof(buffer); i++)
		behind |= buffer[i] != 0xaa;
	printf("%s %s: result %d, unset fields %s, bytes behind %s\n", result || unset || behind ? "FAIL" : "ok", name, result,
		unset ? "not cleared" : "0", behind ? "written" : "untouched");
	bad |= result || unset || behind;
	memset(buffer, 0xaa, sizeof(buffer));
}

int main(void)
{
	const size_t generation = offsetof(struct stat, st_gen), size = sizeof(struct stat);
	int file = open("/usr", O_RDONLY);

	memset(buffer, 0xaa, sizeof(buffer));
	check("stat", stat("/usr", (struct stat*)buffer), generation, size);
	check("lstat", lstat("/usr", (struct stat*)buffer), generation, size);
	check("fstat", fstat(file, (struct stat*)buffer), generation, size);
	check("fstatat", fstatat(AT_FDCWD, "/usr", (struct stat*)buffer, 0), generation, size);
#ifdef __x86_64__
	check("old stat", old_stat("/usr", buffer), old_generation, old_size);
	check("old lstat", old_lstat("/usr", buffer), old_generation, old_size);
	check("old fstat", old_fstat(file, buffer), old_generation, old_size);
#endif
	printf(bad ? "FAIL\n" : "PASS\n");
	return bad;
}
