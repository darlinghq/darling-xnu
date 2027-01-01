// Lookups in the mount table: the answers, and that an unchanged table is split into fields only once.
// Runs the production mount_table.c against a table made here.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <darling/emulation/common/guarded/table.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/mount_table.h>

static int source_fd = -1;
static int table_changed;
static int reads;
static int splits;
static int failures;
static int failing_mmaps;
static guard_entry_options_t guard_options;
static int guard_options_fd;

int errno_linux_to_bsd(int error) { return error; }
int guard_table_add(int fd, guard_flags_t flags, guard_entry_options_t* options) { (void)flags; guard_options = *options; guard_options_fd = fd; return 0; }
int guard_table_remove(int fd) { (void)fd; return 0; }
long close_internal(int fd) { return close(fd); }
long sys_open_nocancel(const char* path, int flags, unsigned int mode) { (void)path; (void)flags; (void)mode; return dup(source_fd); }
void* sys_mmap(void* a, unsigned long n, int prot, int flags, int fd, long off)
{
	(void)a; (void)flags; (void)off;
	if (failing_mmaps > 0)
	{
		failing_mmaps--;
		return (void*)-12l;
	}
	return mmap(NULL, n, prot, MAP_ANONYMOUS | MAP_PRIVATE, fd, 0);
}
long sys_munmap(void* a, unsigned long n) { return munmap(a, n); }

char* counting_strtok_r(char* s, const char* delim, char** save)
{
	splits++;
	return strtok_r(s, delim, save);
}

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	if (nr == __NR_ppoll
#ifdef __NR_poll
		|| nr == __NR_poll
#endif
	)
	{
		short* revents = (short*)((char*)a1 + 6);
		*revents = table_changed ? 0x002 | 0x008 : 0; // POLLPRI | POLLERR, reported once per change
		table_changed = 0;
		return *revents != 0;
	}
	if (nr == __NR_lseek)
		reads++;
	return syscall(nr, a1, a2, a3, a4, a5, a6);
}

static void set_table(const char* text)
{
	if (source_fd < 0)
		source_fd = memfd_create("mounts", 0);
	if (ftruncate(source_fd, 0) != 0 || pwrite(source_fd, text, strlen(text), 0) != (ssize_t)strlen(text))
		abort();
	table_changed = 1;
}

static void check(int ok, const char* name)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", name);
	failures += !ok;
}

static void lookup(const char* path, const char* on, const char* type, const char* from)
{
	char o[1024], t[16], f[1024], name[2300];
	long ret = mount_table_lookup(path, o, sizeof(o), t, sizeof(t), f, sizeof(f));
	snprintf(name, sizeof(name), "%.60s is on %.60s (%s, %.60s)", path, o, t, f);
	check(ret == 0 && !strcmp(o, on) && !strcmp(t, type) && !strcmp(f, from), name);
}

static long list(void* context, const char* on, const char* type, const char* from, const char* options)
{
	char* out = context;
	sprintf(out + strlen(out), "%s|%s|%s|%s\n", on, type, from, options);
	return 0;
}

static long stop_at_second(void* context, const char* on, const char* type, const char* from, const char* options)
{
	(void)on; (void)type; (void)from; (void)options;
	return ++*(int*)context == 2 ? 7 : 0;
}

int main(int argc, char** argv)
{
	static const char table[] =
		"/dev/root / ext4 rw,relatime 0 0\n"
		"proc /proc proc rw 0 0\n"
		"/dev/home /home btrfs rw,subvol=/@home 0 0\n"
		"first /mnt tmpfs rw 0 0\n"
		"/dev/disk\\0401 /mnt/My\\040Disk vfat ro 0 0\n"
		"second /mnt xfs ro 0 0";
	char type[16], options[1024], listed[4096] = "";
	int visits = 0;

	set_table(table);
	lookup("/", "/", "ext4", "/dev/root");
	lookup("/home", "/home", "btrfs", "/dev/home");
	lookup("/home/a/b", "/home", "btrfs", "/dev/home");
	lookup("/homework", "/", "ext4", "/dev/root");
	lookup("/mnt/My Disk/x", "/mnt/My Disk", "vfat", "/dev/disk 1");
	lookup("/mnt/x", "/mnt", "xfs", "second");
	lookup("relative", "", "", "");

	check(mount_table_enumerate(list, listed) == 0 && !strcmp(listed,
		"/|ext4|/dev/root|rw,relatime\n/proc|proc|proc|rw\n/home|btrfs|/dev/home|rw,subvol=/@home\n"
		"/mnt/My Disk|vfat|/dev/disk 1|ro\n/mnt|xfs|second|ro\n"), "the list leaves out the covered mount");
	check(mount_table_enumerate(stop_at_second, &visits) == 7 && visits == 2, "the visitor can stop the list");
	check(mount_table_mount_at("/mnt", type, sizeof(type), options, sizeof(options)) == 0
		&& !strcmp(type, "xfs") && !strcmp(options, "ro"), "the topmost mount on /mnt");
	check(mount_table_mount_at("/mnt/x", type, sizeof(type), options, sizeof(options)) == -22, "nothing is mounted on /mnt/x");

	reads = splits = 0;
	lookup("/home/again", "/home", "btrfs", "/dev/home");
	check(reads == 0, "an unchanged table is not read again");
	check(splits == 0, "an unchanged table is not split again");

	// no memory for the fields: the lookup fails, and the next one starts over
	char many[12000];
	size_t length = 0;
	for (int i = 0; i < 300; i++)
		length += sprintf(many + length, "s%d /n/%d tmpfs rw 0 0\n", i, i);
	set_table(many);
	failing_mmaps = 1;
	long ret = mount_table_lookup("/n/7", listed, 1024, type, sizeof(type), options, sizeof(options));
	check(ret < 0 || failing_mmaps == 1, "no memory is reported if any is needed");
	failing_mmaps = 0;
	lookup("/n/7", "/n/7", "tmpfs", "s7");

	// a forked child reads the table through its own descriptor
	guard_options.close(guard_options_fd);
	reads = 0;
	lookup("/n/8", "/n/8", "tmpfs", "s8");
	check(reads == 1, "a forked child reads the table itself");

	// more text and more mounts than the first buffers hold, then fewer again
	char* big = malloc(200000);
	size_t used = 0;
	for (int i = 0; i < 2000; i++)
		used += sprintf(big + used, "src%d /m/%d tmpfs rw,size=%dk,mode=0755,inode64 0 0\n", i, i, i);
	set_table(big);
	lookup("/m/0/x", "/m/0", "tmpfs", "src0");
	lookup("/m/1999/x", "/m/1999", "tmpfs", "src1999");
	set_table("a / ext4 rw 0 0\n");
	lookup("/m/1999/x", "/", "ext4", "a");
	set_table("");
	lookup("/x", "", "", "");
	set_table(table);

	if (argc > 1)
	{
		char o[1024], f[1024];
		struct timespec a, b;
		int n = atoi(argv[1]);
		clock_gettime(CLOCK_MONOTONIC, &a);
		for (int i = 0; i < n; i++)
			mount_table_lookup("/home/user/project/src", o, sizeof(o), type, sizeof(type), f, sizeof(f));
		clock_gettime(CLOCK_MONOTONIC, &b);
		printf("time: %.0f ns per lookup\n", ((b.tv_sec - a.tv_sec) * 1e9 + b.tv_nsec - a.tv_nsec) / n);
	}
	free(big);
	return failures != 0;
}
