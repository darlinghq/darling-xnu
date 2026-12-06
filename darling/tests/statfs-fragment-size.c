// Host test for statfs_linux_to_bsd64() in conversion/stat/common.c: Linux counts the blocks of a filesystem in
// units of f_frsize and reports the preferred transfer size as f_bsize; macOS counts them in f_bsize and reports the
// transfer size as f_iosize. The two Linux fields are equal on most local filesystems, so a guest run cannot show a
// difference; this test feeds the conversion filesystems where they differ.
#define _DEFAULT_SOURCE
// common.c converts to struct stat64 (darling_stat64_t), which glibc only declares with the LFS64 interfaces
#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

// The unit converts stat structures too: map the BSD member names it uses onto the host's struct stat so it compiles.
#undef st_atime
#undef st_mtime
#undef st_ctime
#define st_atimespec st_atim
#define st_mtimespec st_mtim
#define st_ctimespec st_ctim
#define st_flags st_mode

#include "../src/libsystem_kernel/emulation/src/conversion/stat/common.c"

long sys_getuid(void) { return 0; }
long sys_getgid(void) { return 0; }

static int failures;

static void check(const char* name, int ok)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (!ok)
		failures++;
}

static void convert(long bsize, long frsize, unsigned long long blocks, struct bsd_statfs64* out)
{
	struct linux_statfs64 l;
	memset(&l, 0, sizeof(l));
	l.f_bsize = bsize;
	l.f_frsize = frsize;
	l.f_blocks = blocks;
	l.f_bfree = blocks / 2;
	l.f_bavail = blocks / 4;
	statfs_linux_to_bsd64(&l, out);
}

int main(void)
{
	struct bsd_statfs64 b;

	// a network filesystem: 1 MiB transfers, counts in 4 KiB fragments (1 GiB in all)
	convert(1048576, 4096, 262144, &b);
	check("f_bsize is the unit of the block counts", b.f_bsize == 4096);
	check("f_iosize is the transfer size", b.f_iosize == 1048576);
	check("blocks times f_bsize is the size of the volume", (unsigned long long) b.f_blocks * b.f_bsize == 1073741824ULL);
	check("free blocks times f_bsize is the free space", (unsigned long long) b.f_bfree * b.f_bsize == 536870912ULL);
	check("available blocks times f_bsize is the available space", (unsigned long long) b.f_bavail * b.f_bsize == 268435456ULL);

	// a fragment size larger than the transfer size
	convert(512, 4096, 100, &b);
	check("a fragment size above the transfer size is still the unit", b.f_bsize == 4096 && b.f_iosize == 512);

	// equal fields (ext4, tmpfs): nothing changes
	convert(4096, 4096, 100, &b);
	check("equal fields give equal fields", b.f_bsize == 4096 && b.f_iosize == 4096);

	// a kernel that leaves f_frsize 0: the counts are in f_bsize
	convert(4096, 0, 100, &b);
	check("an absent f_frsize falls back to f_bsize", b.f_bsize == 4096 && b.f_iosize == 4096);

	if (failures == 0)
		printf("PASS: statfs_fragment_size\n");
	return failures != 0;
}
