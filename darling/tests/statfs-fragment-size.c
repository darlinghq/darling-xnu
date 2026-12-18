// Host test for statfs_linux_to_bsd64() in conversion/stat/common.c: Linux counts the blocks of a filesystem in
// units of f_frsize and reports the preferred transfer size as f_bsize; macOS counts them in f_bsize and reports the
// transfer size as f_iosize. The two Linux fields are equal on most local filesystems, so a guest run cannot show a
// difference; this test feeds the conversion filesystems where they differ.
// Also exercise the stat owner conversions with a paired credential stub.
#define _DEFAULT_SOURCE
// common.c converts to struct stat64 (darling_stat64_t), which glibc only declares with the LFS64 interfaces
#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <stdlib.h>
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

// The namespace-map helpers are not exercised by this host fixture.
long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)nr;
	abort();
}
unsigned long long __simple_atoi(const char* str, const char** endp)
{
	(void)str; (void)endp;
	abort();
}

static unsigned int owner_reads;
void __getuidgid(int32_t* uid, int32_t* gid)
{
	owner_reads++;
	*uid = -2;
	*gid = INT32_MIN;
}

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
	struct linux_stat native = {0};
	struct stat narrow = {0};
	darling_stat64_t wide = {0};
	stat_linux_to_bsd(&native, &narrow);
	check("narrow stat reads one unsigned owner pair", owner_reads == 1 &&
		narrow.st_uid == UINT32_C(0xfffffffe) && narrow.st_gid == UINT32_C(0x80000000));
	stat_linux_to_bsd64(&native, &wide);
	check("wide stat reads one unsigned owner pair", owner_reads == 2 &&
		wide.st_uid == UINT32_C(0xfffffffe) && wide.st_gid == UINT32_C(0x80000000));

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
