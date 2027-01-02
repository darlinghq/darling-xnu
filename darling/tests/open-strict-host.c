// Host test of O_NOFOLLOW_ANY, O_RESOLVE_BENEATH, O_SEARCH/O_EXEC and the matching AT_ flags: the production
// openat, faccessat, fchmodat, unlinkat and linkat handlers over the production path lookup, on the host kernel.
// Build and run with run-open-strict-host.sh. See open-strict-host.md.

#define TEST 1
#define LINUX_AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW
#include "../src/libsystem_kernel/emulation/src/linux_premigration/name_equivalence.c"
#define main vchroot_cli_main
#include "../src/libsystem_kernel/emulation/src/linux_premigration/vchroot_userspace.c"
#undef main

#include <ftw.h>
#include <stdarg.h>

// Darwin values (<sys/fcntl.h>, <sys/errno.h>)
enum { D_RDONLY = 0, D_WRONLY = 1, D_NONBLOCK = 4, D_NOFOLLOW = 0x100, D_CREAT = 0x200, D_TRUNC = 0x400, D_EXCL = 0x800, D_BENEATH = 0x1000,
	D_DIRECTORY = 0x100000, D_SYMLINK = 0x200000, D_NOFOLLOW_ANY = 0x20000000, D_EXEC = 0x40000000,
	D_SEARCH = D_EXEC | D_DIRECTORY };
enum { D_AT_FDCWD = -2, D_AT_NOFOLLOW = 0x20, D_AT_FOLLOW = 0x40, D_AT_REMOVEDIR = 0x80, D_AT_NOFOLLOW_ANY = 0x800, D_AT_BENEATH = 0x2000 };
enum { D_ENOENT = 2, D_EBADF = 9, D_EACCES = 13, D_EEXIST = 17, D_EXDEV = 18, D_ENOTDIR = 20, D_EISDIR = 21, D_EINVAL = 22, D_ELOOP = 62, D_EOPNOTSUPP = 102,
	D_ENOTCAPABLE = 107 };

long sys_openat_nocancel(int fd, const char* filename, int flags, unsigned int mode);
long sys_faccessat(int fd, const char* filename, int amode, int flag);
long sys_fchmodat(int fd, const char* path, int mode, int flag);
long sys_unlinkat(int fd, const char* path, int flag);
long sys_linkat(int fd, const char* path, int fdlink, const char* link, int flag);

// what the handlers need from the rest of libsystem_kernel
static void (*before_openat2)(void);
static int openat2_error, faccessat2_error, openat_error;

long linux_syscall(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	if (nr == SYS_openat && openat_error)
		return -openat_error;
	if (nr == SYS_faccessat2 && faccessat2_error)
		return -faccessat2_error;
	if (nr == SYS_openat2)
	{
		if (openat2_error)
			return -openat2_error;
		if (before_openat2)
			before_openat2();
	}
	long r = syscall(nr, a1, a2, a3, a4, a5, a6);
	return r == -1 ? -errno : r;
}
long pthread_cancelable_syscall_restart(long a1, long a2, long a3, long a4, long a5, long a6, int nr)
{
	return linux_syscall(a1, a2, a3, a4, a5, a6, nr);
}
int pthread_testcancel_presyscall(void) { return 0; }
int get_perthread_wd(void) { return AT_FDCWD; }
long nofile_limit_check_new(long fd) { return fd; }
int bpf_device_minor(const char* path) { (void)path; return -1; }
long bpf_device_open(int minor, int flags) { (void)minor; (void)flags; return -D_EINVAL; }
int appledouble_unlink_begin(int dfd, const char* path) { (void)dfd; (void)path; return 0; }
void appledouble_unlink_end(int dfd, const char* path) { (void)dfd; (void)path; }
void __simple_printf(const char* format, ...) { (void)format; }
void __simple_abort(void) { abort(); }
#undef __simple_sprintf // vchroot_userspace.c maps it to sprintf
int __simple_sprintf(char* out, const char* format, ...)
{
	va_list args;
	va_start(args, format);
	int n = vsprintf(out, format, args);
	va_end(args);
	return n;
}
bool host_platform_is_android(void) { return false; }
// no volume here stores links as XSym files; Example (#bybylang): fn xsym_stat_fixup(dir, path, st) { false }
int xsym_stat_fixup(int dfd, const char* path, struct linux_stat* st) { (void)dfd; (void)path; (void)st; return 0; }
// so link() keeps the host's own answer; Example (#bybylang): fn xsym_create(dir, path, target) { EOPNOTSUPP }
int xsym_create(int dfd, const char* path, const char* target) { (void)dfd; (void)path; (void)target; return -EOPNOTSUPP; }
int dserver_rpc_console_open(int* out) { *out = -D_EINVAL; return 0; }

static int failures;
static char S[600], P[700]; // scratch directory, prefix

static void die(const char* what)
{
	printf("FAIL setup: %s: %s\n", what, strerror(errno));
	exit(2);
}

static const char* host(const char* rel)
{
	static char p[4][1500];
	static int i;
	i = (i + 1) % 4;
	snprintf(p[i], sizeof(p[i]), "%s%s", P, rel);
	return p[i];
}

static void mkd(const char* rel) { if (mkdir(host(rel), 0755)) die(rel); }
static void mkl(const char* rel, const char* target) { if (symlink(target, host(rel))) die(rel); }
static void mkf(const char* rel)
{
	int fd = open(host(rel), O_CREAT | O_WRONLY, 0644);
	if (fd < 0)
		die(rel);
	close(fd);
}

static int rm_entry(const char* path, const struct stat* st, int type, struct FTW* ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

static void check(const char* what, bool ok, long got)
{
	if (!ok)
	{
		failures++;
		printf("FAIL %s (got %ld)\n", what, got);
	}
}

// want 0: a descriptor, else the Darwin error
static void expect_open(int line, int dfd, const char* path, int flags, int want)
{
	long rv = sys_openat_nocancel(dfd, path, flags, 0644);
	char what[1700];
	snprintf(what, sizeof(what), "line %d: open %s flags %#x, wanted %d", line, path, flags, -want);
	check(what, want ? rv == -want : rv >= 0, rv);
	if (rv >= 0)
		close(rv);
}
#define OPEN(path, flags, want) expect_open(__LINE__, D_AT_FDCWD, path, flags, want)
#define OPENAT(dfd, path, flags, want) expect_open(__LINE__, dfd, path, flags, want)
#define CALL(expr, want) do { long rv_ = (expr); char w_[64]; snprintf(w_, sizeof(w_), "line %d", __LINE__); \
	check(w_, rv_ == -(want), rv_); } while (0)

static void swap_dir_for_link(void)
{
	before_openat2 = NULL;
	if (rename(host("/d/sub"), host("/d/sub.moved")) || symlink(host("/outside"), host("/d/sub")))
		die("swap");
}
// another directory takes the name of the one a descriptor was opened on
static void replace_start_dir(void)
{
	before_openat2 = NULL;
	if (rename(host("/r"), host("/r.moved")) || mkdir(host("/r"), 0755) || mkdir(host("/r/sub"), 0755))
		die("rename start");
	int fd = open(host("/r/sub/file"), O_CREAT | O_WRONLY, 0644);
	if (fd < 0 || write(fd, "other", 5) != 5)
		die("other file");
	close(fd);
}

// the descriptor must lead to the (empty) file of the directory dfd was opened on
static void expect_original(int line, long rv)
{
	char what[64], c;
	snprintf(what, sizeof(what), "line %d: stayed in the renamed directory", line);
	check(what, rv >= 0 && read(rv, &c, 1) == 0, rv);
	if (rv >= 0)
		close(rv);
}

static void restore_dir(void)
{
	if (unlink(host("/d/sub")) || rename(host("/d/sub.moved"), host("/d/sub")))
		die("restore");
}

int main(void)
{
	const char* tmp = getenv("TMPDIR");
	char tmpl[500];
	snprintf(tmpl, sizeof(tmpl), "%s/open-strict-XXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(tmpl) || !realpath(tmpl, S))
		die("mkdtemp");

	// the prefix is reached through a host link: links above the guest's root are not the guest's
	snprintf(P, sizeof(P), "%s/real", S);
	if (mkdir(P, 0755))
		die(P);
	snprintf(P, sizeof(P), "%s/hostlink", S);
	if (symlink("real", P))
		die(P);
	snprintf(P, sizeof(P), "%s/hostlink/prefix", S);
	if (mkdir(P, 0755))
		die(P);

	mkd("/Volumes");
	mkd("/Volumes/SystemRoot");
	mkd("/d");
	mkd("/d/sub");
	mkf("/d/sub/file");
	mkf("/d/file");
	mkd("/outside");
	mkf("/outside/file");
	mkl("/d/last", "file");            // final link
	mkl("/d/mid", "sub");              // middle link
	mkl("/d/abs", "/d/file");          // absolute link, staying inside
	mkl("/d/up", "../outside/file");   // relative link leaving /d
	mkl("/d/sub/back", "../file");     // relative link that stays in /d
	mkl("/d/dangling", "nowhere");
	mkl("/d/dirlink", "sub");
	mkf("/d/tool");
	mkd("/d/search");
	mkf("/d/search/file");
	mkd("/d/closed");
	if (chmod(host("/d/tool"), 0755) || chmod(host("/d/search"), 0111) || chmod(host("/d/closed"), 0600))
		die("chmod");

	int pfd = open(P, O_RDONLY | O_DIRECTORY);
	if (pfd < 0)
		die("open prefix");
	__darling_vchroot(pfd);
	close(pfd);
	int d = open(host("/d"), O_RDONLY | O_DIRECTORY);
	if (d < 0)
		die("open d");

	// O_NOFOLLOW_ANY
	OPEN("/d/sub/file", D_NOFOLLOW_ANY, 0);
	OPEN("/d/sub/../file", D_NOFOLLOW_ANY, 0);
	OPEN("/d/last", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/mid/file", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/abs", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/dirlink/", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/MID/file", D_NOFOLLOW_ANY, D_ELOOP);      // a link under another spelling
	OPEN("/d/LAST", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/SUB/FILE", D_NOFOLLOW_ANY, 0);
	OPEN("/d/missing/../mid/file", D_NOFOLLOW_ANY, D_ENOENT);
	OPEN("/d/last", 0, 0);                              // without the flag links are followed
	OPEN("/d/mid/file", 0, 0);
	OPEN("/d/last", D_NOFOLLOW_ANY | D_NOFOLLOW, D_EINVAL);
	OPEN("/d/last", D_NOFOLLOW_ANY | D_SYMLINK, 0);     // the link itself
	OPEN("/d/mid/file", D_NOFOLLOW_ANY | D_SYMLINK, D_ELOOP);
	OPEN("/d/sub/new", D_WRONLY | D_CREAT | D_NOFOLLOW_ANY, 0);
	OPEN("/d/dangling", D_WRONLY | D_CREAT | D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/dangling", D_WRONLY | D_CREAT | D_EXCL | D_NOFOLLOW_ANY, D_EEXIST);
	OPEN("/d/mid/new", D_WRONLY | D_CREAT | D_NOFOLLOW_ANY, D_ELOOP);
	check("nothing created through a link", access(host("/d/nowhere"), F_OK) && access(host("/d/sub/new2"), F_OK), 0);
	OPENAT(d, "sub/file", D_NOFOLLOW_ANY, 0);
	OPENAT(d, "mid/file", D_NOFOLLOW_ANY, D_ELOOP);

	// a host path through /Volumes/SystemRoot: the host's links are links to the guest there
	char via[1600];
	snprintf(via, sizeof(via), "/Volumes/SystemRoot%s/real/prefix/d/file", S);
	OPEN(via, D_NOFOLLOW_ANY, 0);
	snprintf(via, sizeof(via), "/Volumes/SystemRoot%s/hostlink/prefix/d/file", S);
	OPEN(via, D_NOFOLLOW_ANY, D_ELOOP);

	// O_RESOLVE_BENEATH
	OPENAT(d, "sub/file", D_BENEATH, 0);
	OPENAT(d, "sub/../file", D_BENEATH, 0);
	OPENAT(d, "sub/./../sub/file", D_BENEATH, 0);
	OPENAT(d, "mid/../file", D_BENEATH, 0);
	OPENAT(d, "last", D_BENEATH, 0);
	OPENAT(d, "sub/back", D_BENEATH, 0);
	OPENAT(d, "MID/file", D_BENEATH, 0);
	OPENAT(d, "..", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "../d/file", D_BENEATH, D_ENOTCAPABLE);   // leaving counts even when the path comes back
	OPENAT(d, "sub/../../outside/file", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "up", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "abs", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "/d/file", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "/dev/console", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(d, "missing/../../outside/file", D_BENEATH, D_ENOENT);
	OPENAT(d, "sub/new2", D_WRONLY | D_CREAT | D_BENEATH, 0);
	OPENAT(d, "../escaped", D_WRONLY | D_CREAT | D_BENEATH, D_ENOTCAPABLE);
	check("nothing created outside", access(host("/escaped"), F_OK) != 0, 0);
	OPENAT(d, "sub/file", D_BENEATH | D_NOFOLLOW_ANY, 0);
	OPENAT(d, "last", D_BENEATH | D_NOFOLLOW_ANY, D_ELOOP);
	if (chdir(host("/d")))
		die("chdir");
	OPEN("sub/file", D_BENEATH, 0);
	OPEN("../outside/file", D_BENEATH, D_ENOTCAPABLE);
	if (chdir("/"))
		die("chdir /");

	// a link put in place between the lookup and the open
	before_openat2 = swap_dir_for_link;
	OPENAT(d, "sub/file", D_NOFOLLOW_ANY, D_ELOOP);
	restore_dir();
	before_openat2 = swap_dir_for_link;
	OPENAT(d, "sub/file", D_BENEATH, D_ENOTCAPABLE); // looked up again: the link is absolute
	restore_dir();
	// without openat2() (Linux < 5.6, seccomp) the lookup's answer stands
	const int unavailable[] = { ENOSYS, EPERM };
	for (int i = 0; i < 2; i++)
	{
		openat2_error = unavailable[i];
		OPENAT(d, "sub/file", D_NOFOLLOW_ANY, 0);
		OPENAT(d, "mid/file", D_NOFOLLOW_ANY, D_ELOOP);
		openat2_error = 0;
	}

	// the starting directory renamed between the lookup and the open
	mkd("/r");
	mkd("/r/sub");
	mkf("/r/sub/file");
	int r = open(host("/r"), O_RDONLY | O_DIRECTORY);
	before_openat2 = replace_start_dir;
	expect_original(__LINE__, sys_openat_nocancel(r, "sub/file", D_BENEATH, 0));
	close(r);
	before_openat2 = NULL;

	// flags openat2() is stricter about than openat()
	OPENAT(d, "last", D_SYMLINK | D_NOFOLLOW_ANY | D_NONBLOCK, 0);
	long m = sys_openat_nocancel(d, "sub/mode", D_WRONLY | D_CREAT | D_NOFOLLOW_ANY, 0100644);
	check("create with file type bits in the mode", m >= 0, m);
	if (m >= 0)
		close(m);

	// Darling's links to host directories are mounts, so a strict lookup goes through them
	char top[256], target[1800], mount_path[1800];
	snprintf(top, sizeof(top), "%.*s", (int)strcspn(S + 1, "/"), S + 1);
	snprintf(target, sizeof(target), "/Volumes/SystemRoot/%s", top);
	snprintf(mount_path, sizeof(mount_path), "/%s", top);
	mkl(mount_path, target);
	mkl("/dev", "Volumes/SystemRoot/dev");
	mkd("/private");
	mkl("/private/tmp", "../Volumes/SystemRoot/tmp");
	mkl("/private/other", "../Volumes/SystemRoot/tmp"); // not one of Darling's
	mkl("/dev2", "Volumes/SystemRoot/dev");
	mkl("/d/dev", "../Volumes/SystemRoot/dev");
	OPEN("/dev/null", D_NOFOLLOW_ANY, 0);
	OPEN("/private/tmp", D_NOFOLLOW_ANY, 0);
	OPEN("/private/tmp/open-strict-absent", D_NOFOLLOW_ANY, D_ENOENT);
	snprintf(mount_path, sizeof(mount_path), "%s/real/prefix/d/file", S);
	OPEN(mount_path, D_NOFOLLOW_ANY, 0);
	OPEN("/private/other", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/dev2/null", D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/dev/null", D_NOFOLLOW_ANY, D_ELOOP);
	int top_fd = open(P, O_RDONLY | O_DIRECTORY), private_fd = open(host("/private"), O_RDONLY | O_DIRECTORY);
	OPENAT(top_fd, "dev/null", D_BENEATH, 0);
	OPENAT(private_fd, "tmp", D_BENEATH, 0);
	OPENAT(top_fd, "dev/..", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(private_fd, "tmp/../d", D_BENEATH, D_ENOTCAPABLE);
	OPENAT(top_fd, "dev2/null", D_BENEATH, 0);          // a relative link that stays below
	OPENAT(d, "dev/null", D_BENEATH, D_ENOTCAPABLE);    // leaves /d
	close(top_fd);
	close(private_fd);

	// the Termux layout: /private/tmp leads to the tmp below an installation prefix on the host
	char termux[1800];
	snprintf(termux, sizeof(termux), "%s/termux", S);
	if (mkdir(termux, 0755))
		die(termux);
	snprintf(termux, sizeof(termux), "%s/termux/tmp", S);
	if (mkdir(termux, 0755))
		die(termux);
	const struct { const char* below; int want; } targets[] = {
		{ "/termux/tmp", 0 },
		{ "/termux/../termux/tmp", D_ELOOP },
		{ "/termux", D_ELOOP },
	};
	for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); i++)
	{
		snprintf(target, sizeof(target), "../Volumes/SystemRoot%s%s", S, targets[i].below);
		if (unlink(host("/private/tmp")))
			die("unlink /private/tmp");
		mkl("/private/tmp", target);
		OPEN("/private/tmp", D_NOFOLLOW_ANY, targets[i].want);
	}

	// O_SEARCH and O_EXEC
	long s = sys_openat_nocancel(D_AT_FDCWD, "/d/search", D_SEARCH, 0);
	check("O_SEARCH on a directory without read permission", s >= 0, s);
	if (s >= 0)
	{
		struct stat st;
		char buf[512];
		check("fstat", fstat(s, &st) == 0 && S_ISDIR(st.st_mode), -errno);
		long n = syscall(SYS_getdents64, (int)s, buf, sizeof(buf));
		check("reading the directory fails", n == -1 && errno == EBADF, n);
		OPENAT(s, "file", D_RDONLY, 0);
		OPENAT(s, "file", D_BENEATH, 0);
		check("fchdir", fchdir(s) == 0, -errno);
		if (chdir("/"))
			die("chdir /");
		close(s);
	}
	if (geteuid() != 0)
	{
		OPEN("/d/search", D_RDONLY, D_EACCES);
		OPEN("/d/closed", D_SEARCH, D_EACCES);
		OPEN("/d/file", D_EXEC, D_EACCES);
	}
	OPEN("/d/file", D_SEARCH, D_ENOTDIR);
	OPEN("/d/dirlink", D_SEARCH, 0);
	OPEN("/d/dirlink", D_SEARCH | D_NOFOLLOW_ANY, D_ELOOP);
	OPEN("/d/last", D_EXEC | D_NOFOLLOW, D_ELOOP);
	mkf("/d/execonly");
	if (chmod(host("/d/execonly"), 0111))
		die("chmod");
	long x = sys_openat_nocancel(D_AT_FDCWD, "/d/execonly", D_EXEC, 0);
	check("O_EXEC on an execute-only file", x >= 0, x);
	if (x >= 0)
	{
		char c;
		check("an execute-only descriptor cannot be read", read(x, &c, 1) == -1 && errno == EBADF, -errno);
		close(x);
	}
	OPEN("/d/tool", D_EXEC | D_WRONLY, D_EINVAL);
	OPEN("/d/sub", D_EXEC, D_EISDIR);
	OPEN("/d/last", D_EXEC | D_SYMLINK, D_EACCES);
	if (mkfifo(host("/d/fifo"), 0755))
		die("fifo");
	OPEN("/d/fifo", D_EXEC, D_EACCES);
	OPEN("/d/made", D_EXEC | D_CREAT, 0);
	OPEN("/d/made", D_EXEC | D_TRUNC, 0);
	OPEN("/d/search", D_SEARCH | D_CREAT, D_EINVAL);
	if (mknod(host("/d/socket"), S_IFSOCK | 0755, 0))
		die("socket");
	OPEN("/d/socket", D_EXEC, D_EOPNOTSUPP);
	openat_error = EXDEV; // not a refusal to leave anywhere
	OPEN("/d/file", D_RDONLY, D_EXDEV);
	openat_error = 0;
	// readable objects get an ordinary descriptor, so the calls O_PATH lacks keep working
	long readable = sys_openat_nocancel(D_AT_FDCWD, "/d/sub", D_SEARCH, 0);
	check("fsync and fchmod on an O_SEARCH descriptor",
		readable >= 0 && fsync(readable) == 0 && fchmod(readable, 0755) == 0, -errno);
	if (readable >= 0)
		close(readable);

	// AT_SYMLINK_NOFOLLOW_ANY and AT_RESOLVE_BENEATH
	CALL(sys_faccessat(d, "sub/file", R_OK, D_AT_NOFOLLOW_ANY | D_AT_BENEATH), 0);
	CALL(sys_faccessat(d, "mid/file", R_OK, D_AT_NOFOLLOW_ANY), D_ELOOP);
	CALL(sys_faccessat(d, "MID/file", R_OK, D_AT_NOFOLLOW_ANY), D_ELOOP); // no openat2() behind this one
	CALL(sys_faccessat(d, "last", F_OK, D_AT_NOFOLLOW_ANY), 0); // the final link is looked at itself
	CALL(sys_faccessat(d, "up", F_OK, D_AT_BENEATH), D_ENOTCAPABLE);
	CALL(sys_fchmodat(d, "sub/file", 0644, D_AT_NOFOLLOW_ANY), 0);
	CALL(sys_fchmodat(d, "mid/file", 0600, D_AT_NOFOLLOW_ANY), D_ELOOP);
	CALL(sys_fchmodat(d, "../outside/file", 0600, D_AT_BENEATH), D_ENOTCAPABLE);
	faccessat2_error = ENOSYS; // Linux < 5.8
	CALL(sys_faccessat(d, "sub/file", R_OK, D_AT_NOFOLLOW_ANY), 0);
	CALL(sys_faccessat(d, "last", F_OK, D_AT_NOFOLLOW_ANY), 0);
	CALL(sys_faccessat(d, "absent", F_OK, D_AT_NOFOLLOW_ANY), D_ENOENT);
	faccessat2_error = 0;
	CALL(sys_linkat(d, "mid/file", d, "linked", D_AT_NOFOLLOW_ANY), D_ELOOP);
	CALL(sys_linkat(d, "up", d, "linked", D_AT_FOLLOW | D_AT_BENEATH), D_ENOTCAPABLE);
	CALL(sys_linkat(d, "sub/file", d, "linked", D_AT_NOFOLLOW_ANY | D_AT_BENEATH), 0);
	CALL(sys_unlinkat(d, "linked", D_AT_BENEATH), 0);
	CALL(sys_unlinkat(d, "mid/file", D_AT_NOFOLLOW_ANY), D_ELOOP);
	CALL(sys_unlinkat(d, "../outside/file", D_AT_BENEATH), D_ENOTCAPABLE);
	CALL(sys_unlinkat(d, "dangling", D_AT_NOFOLLOW_ANY), 0); // the link itself
	CALL(sys_unlinkat(d, "sub/new", D_AT_NOFOLLOW_ANY | D_AT_BENEATH), 0);
	check("refused unlinks removed nothing", !access(host("/d/sub/file"), F_OK) && !access(host("/outside/file"), F_OK), 0);

	if (chmod(host("/d/search"), 0755) || chmod(host("/d/closed"), 0755) || nftw(S, rm_entry, 16, FTW_DEPTH | FTW_PHYS))
		die("remove scratch directory");
	if (failures)
	{
		printf("FAILED %d\n", failures);
		return 1;
	}
	printf("PASS strict open\n");
	return 0;
}
