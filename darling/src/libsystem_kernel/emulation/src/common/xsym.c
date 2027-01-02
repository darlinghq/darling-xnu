// Made by Lê Đình Quốc Hưng @bobbyshop-vui

/*
 * Symbolic links on FAT and exFAT volumes.
 *
 * Neither filesystem can hold a symbolic link, and Linux's drivers fail
 * symlink() on them with EPERM, so a macOS program extracting an archive or
 * building a tree onto such a disk loses every link.  Instead, a link is
 * stored as a small regular file in the Minshall+French ("XSym") format,
 * which the path resolver, lstat(), readlink() and symlink() below treat as
 * a symbolic link.  The file is exactly XSYM_FILE_SIZE bytes:
 *
 *   "XSym\n"  target length as 4 decimal digits  "\n"
 *   MD5 of the target as 32 lowercase hex digits  "\n"
 *   target  "\n"  then spaces up to XSYM_FILE_SIZE bytes
 *
 * Format reference: Samba wiki, "UNIX Extensions", Minshall+French symlinks
 * (https://wiki.samba.org/index.php/UNIX_Extensions); the Linux CIFS client
 * reads and writes the same files with its "mfsymlinks" mount option.
 *
 * QUIRK: symbolic links on FAT/exFAT volumes are stored as XSym files and
 * reported as symbolic links (lstat S_IFLNK, readlink, followed during path
 * lookup).  Evidence: the public format documentation above, and public
 * reports that macOS keeps symbolic links on FAT volumes in this format;
 * inference tier, pending maintainer approval.  Only filesystems whose
 * statfs type is exFAT or MS-DOS are affected.
 * Test: tests/exfat-links.sh in the darling repository.
 */

#include <stdbool.h>
#include <stddef.h>

#include <darling/emulation/common/xsym.h>
#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>
#include <darling/emulation/conversion/duct_errno.h>
#include <darling/emulation/conversion/fcntl/open.h>
#include <darling/emulation/conversion/stat/common.h>
#include <darling/emulation/conversion/common_at.h>

extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);
extern void* memset(void* dest, int c, __SIZE_TYPE__ n);
extern int memcmp(const void* a, const void* b, __SIZE_TYPE__ n);
extern __SIZE_TYPE__ strlen(const char* s);

#define EXFAT_SUPER_MAGIC 0x2011BAB0
#define MSDOS_SUPER_MAGIC 0x4d44
#define XSYM_HEADER_SIZE 43
#define XSYM_S_IFMT 0170000
#define XSYM_S_IFREG 0100000
#define XSYM_S_IFLNK 0120000

/*
 * MD5, written from the algorithm description in RFC 1321.  Used only as
 * the checksum the XSym format requires, never for security.
 */
static const unsigned int md5_k[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};

static const unsigned char md5_shift[4][4] = {
	{ 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 },
};

// one 64-byte round of MD5; Example (#bybylang): fn md5_block(state, block) { m = words_le(block); for i in 0..64 { mix(a, b, c, d, m[g(i)]) }; state += (a, b, c, d) }
static void md5_block(unsigned int state[4], const unsigned char block[64])
{
	unsigned int m[16];
	unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
	int i;

	for (i = 0; i < 16; i++)
	{
		// four bytes, low first, make a word; Example (#bybylang): m[i] = u32_le(block[4*i..4*i+4])
		m[i] = (unsigned int)block[i * 4] | ((unsigned int)block[i * 4 + 1] << 8)
			| ((unsigned int)block[i * 4 + 2] << 16) | ((unsigned int)block[i * 4 + 3] << 24);
	}

	for (i = 0; i < 64; i++)
	{
		unsigned int f, tmp;
		int g, round = i / 16;

		switch (round)
		{
			case 0: f = (b & c) | (~b & d); g = i; break;
			case 1: f = (d & b) | (~d & c); g = (5 * i + 1) % 16; break;
			case 2: f = b ^ c ^ d; g = (3 * i + 5) % 16; break;
			default: f = c ^ (b | ~d); g = (7 * i) % 16; break;
		}

		tmp = d;
		d = c;
		c = b;
		f += a + md5_k[i] + m[g];
		// rotate left and add; Example (#bybylang): b += rotl(f, shift)
		b += (f << md5_shift[round][i % 4]) | (f >> (32 - md5_shift[round][i % 4]));
		a = tmp;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
}

/* MD5 of data (len <= XSYM_TARGET_MAX) as 32 lowercase hex digits. */
// MD5 with the padding of RFC 1321, as hex; Example (#bybylang): fn md5_hex(data) { hex(md5(data + 0x80 + zeros + bit_length)) }
static void md5_hex(const char* data, int len, char out[32])
{
	static const char hex[] = "0123456789abcdef";
	unsigned int state[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
	unsigned char block[64];
	unsigned long long bits = (unsigned long long)len * 8;
	int pos = 0, i;

	while (len - pos >= 64)
	{
		md5_block(state, (const unsigned char*)data + pos);
		pos += 64;
	}

	memset(block, 0, sizeof(block));
	// the last partial block; Example (#bybylang): block = data[pos..]
	memcpy(block, data + pos, len - pos);
	block[len - pos] = 0x80;
	if (len - pos >= 56)
	{
		md5_block(state, block);
		memset(block, 0, sizeof(block));
	}
	for (i = 0; i < 8; i++)
		block[56 + i] = (unsigned char)(bits >> (8 * i));
	md5_block(state, block);

	for (i = 0; i < 16; i++)
	{
		unsigned char byte = (unsigned char)(state[i / 4] >> (8 * (i % 4)));
		out[i * 2] = hex[byte >> 4];
		out[i * 2 + 1] = hex[byte & 15];
	}
}

// filesystem type of an open descriptor; Example (#bybylang): fn fs_type(fd) { fstatfs(fd).f_type }
static int fd_statfs_type(int fd, long* type)
{
	struct linux_statfs64 sfs;
	int rv;

#ifdef __NR_fstatfs64
	rv = LINUX_SYSCALL(__NR_fstatfs64, fd, sizeof(sfs), &sfs);
#else
	rv = LINUX_SYSCALL(__NR_fstatfs, fd, &sfs);
#endif
	if (rv < 0)
		return rv;
	*type = sfs.f_type;
	return 0;
}

// true on exFAT or MS-DOS; Example (#bybylang): fn on_xsym_fs(fd) { fs_type(fd) in [EXFAT, MSDOS] }
int xsym_fd_on_xsym_fs(int fd)
{
	long type;

	if (fd_statfs_type(fd, &type) < 0)
		return 0;
	return (unsigned int)type == EXFAT_SUPER_MAGIC || (unsigned int)type == MSDOS_SUPER_MAGIC;
}

// fstat by the syscall this architecture has; Example (#bybylang): fn fd_fstat(fd) { syscall(fstat64 or fstat, fd) }
static int fd_fstat(int fd, struct linux_stat* st)
{
#ifdef __NR_fstat64
	return LINUX_SYSCALL(__NR_fstat64, fd, st);
#else
	return LINUX_SYSCALL(__NR_fstat, fd, st);
#endif
}

/* Parse an XSym file's contents; returns the target length or -1. */
// checks the header, length and checksum; Example (#bybylang): fn parse(file) { check magic; len = int(file[5..9]); target = file[43..43+len]; check md5(target) == file[10..42]; target }
static int xsym_parse(const char* file, const char** target)
{
	char sum[32];
	int len = 0, i;

	if (memcmp(file, "XSym\n", 5) != 0 || file[9] != '\n' || file[42] != '\n')
		return -1;
	for (i = 5; i < 9; i++)
	{
		if (file[i] < '0' || file[i] > '9')
			return -1;
		len = len * 10 + (file[i] - '0');
	}
	if (len < 1 || len > XSYM_TARGET_MAX)
		return -1;

	md5_hex(file + XSYM_HEADER_SIZE, len, sum);
	if (memcmp(sum, file + 10, 32) != 0)
		return -1;

	*target = file + XSYM_HEADER_SIZE;
	return len;
}

// reads the target of an XSym file; Example (#bybylang): fn read(path) { f = open(path, nofollow); check f is regular and size == 1067 and on_xsym_fs; parse(f.read_all()).target }
int xsym_read(int dfd, const char* path, char* buf, int bufsize)
{
	char file[XSYM_FILE_SIZE];
	struct linux_stat st;
	const char* target;
	int fd, got = 0, len;

	fd = LINUX_SYSCALL(__NR_openat, dfd, path,
		LINUX_O_RDONLY | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC | LINUX_O_LARGEFILE, 0);
	if (fd < 0)
		return (fd == -LINUX_ELOOP) ? -LINUX_EINVAL : fd;

	if (fd_fstat(fd, &st) < 0 || (st.st_mode & XSYM_S_IFMT) != XSYM_S_IFREG
		|| st.st_size != XSYM_FILE_SIZE || !xsym_fd_on_xsym_fs(fd))
	{
		LINUX_SYSCALL(__NR_close, fd);
		return -LINUX_EINVAL;
	}

	// read may return less than asked; Example (#bybylang): while got < 1067 { got += read(fd, file[got..]) or break }
	while (got < XSYM_FILE_SIZE)
	{
		int rv = LINUX_SYSCALL(__NR_read, fd, file + got, XSYM_FILE_SIZE - got);
		if (rv <= 0)
			break;
		got += rv;
	}
	LINUX_SYSCALL(__NR_close, fd);

	if (got != XSYM_FILE_SIZE)
		return -LINUX_EINVAL;
	len = xsym_parse(file, &target);
	if (len < 0)
		return -LINUX_EINVAL;

	memcpy(buf, target, (len < bufsize) ? len : bufsize);
	return len;
}

// makes the stat of an XSym file look like a link; Example (#bybylang): fn fixup(st) { t = read(path) or return 0; st.mode = LNK | 0o755; st.size = t.len; 1 }
int xsym_stat_fixup(int dfd, const char* path, struct linux_stat* st)
{
	char target[XSYM_TARGET_MAX];
	int len;

	if ((st->st_mode & XSYM_S_IFMT) != XSYM_S_IFREG || st->st_size != XSYM_FILE_SIZE)
		return 0;
	len = xsym_read(dfd, path, target, sizeof(target));
	if (len < 0)
		return 0;

	/* Symbolic links on macOS carry mode 0755. */
	st->st_mode = XSYM_S_IFLNK | 0755;
	st->st_size = len;
	return 1;
}

/* Open the directory that will contain (dfd, path). */
// opens the directory of the path; Example (#bybylang): fn open_parent(path) { open(dirname(path) or ".") }
static int open_parent(int dfd, const char* path)
{
	char parent[4096];
	int slash = -1, i;

	for (i = 0; path[i] != '\0'; i++)
	{
		if (path[i] == '/')
			slash = i;
	}
	if (i >= (int)sizeof(parent))
		return -LINUX_ENAMETOOLONG;

	if (slash < 0)
		memcpy(parent, ".", 2);
	else if (slash == 0)
		memcpy(parent, "/", 2);
	else
	{
		memcpy(parent, path, slash);
		parent[slash] = '\0';
	}

	return LINUX_SYSCALL(__NR_openat, dfd, parent,
		LINUX_O_RDONLY | LINUX_O_DIRECTORY | LINUX_O_CLOEXEC, 0);
}

// writes a new XSym file; Example (#bybylang): fn create(path, target) { check on_xsym_fs(parent); write_new(path, "XSym\n" + len4 + "\n" + md5 + "\n" + target + "\n" + spaces) }
int xsym_create(int dfd, const char* path, const char* target)
{
	char file[XSYM_FILE_SIZE];
	int len = strlen(target);
	int fd, written = 0, supported;

	fd = open_parent(dfd, path);
	if (fd < 0)
		return fd;
	supported = xsym_fd_on_xsym_fs(fd);
	LINUX_SYSCALL(__NR_close, fd);
	if (!supported)
		return -LINUX_EOPNOTSUPP;

	if (len == 0)
		return -LINUX_ENOENT;
	if (len > XSYM_TARGET_MAX)
		return -LINUX_ENAMETOOLONG;

	memset(file, ' ', sizeof(file));
	memcpy(file, "XSym\n", 5);
	// the length as four digits; Example (#bybylang): file[5..9] = format(len, "%04d")
	file[5] = '0' + (len / 1000) % 10;
	file[6] = '0' + (len / 100) % 10;
	file[7] = '0' + (len / 10) % 10;
	file[8] = '0' + len % 10;
	file[9] = '\n';
	md5_hex(target, len, file + 10);
	file[42] = '\n';
	memcpy(file + XSYM_HEADER_SIZE, target, len);
	file[XSYM_HEADER_SIZE + len] = '\n';

	fd = LINUX_SYSCALL(__NR_openat, dfd, path,
		LINUX_O_WRONLY | LINUX_O_CREAT | LINUX_O_EXCL | LINUX_O_NOFOLLOW | LINUX_O_CLOEXEC, 0644);
	if (fd < 0)
		return fd;

	// write may be partial; a failed file is removed; Example (#bybylang): while written < 1067 { written += write(fd, file[written..]) or { unlink(path); fail } }
	while (written < XSYM_FILE_SIZE)
	{
		int rv = LINUX_SYSCALL(__NR_write, fd, file + written, XSYM_FILE_SIZE - written);
		if (rv <= 0)
		{
			LINUX_SYSCALL(__NR_close, fd);
			LINUX_SYSCALL(__NR_unlinkat, dfd, path, 0);
			return (rv < 0) ? rv : -LINUX_EIO;
		}
		written += rv;
	}

	return LINUX_SYSCALL(__NR_close, fd);
}
