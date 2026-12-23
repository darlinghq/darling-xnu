/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <darling/emulation/xnu_syscall/bsd/impl/misc/sandbox_policy.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/errno.h>
#include <sys/stat.h>

#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/stat/types.h>
#include <darling/emulation/linux_premigration/ext/for-sandbox.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/fstat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/stat/stat.h>
#include <darling/emulation/xnu_syscall/bsd/impl/unistd/getpid.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

// The calls of the "Sandbox" MAC policy that libsystem_sandbox makes through
// __mac_syscall().
//
// QUIRK: the Sandbox policy's calls are not documented. Their numbers are
// listed in public third-party write-ups (tier 1: Blazakis, "The Apple
// Sandbox", 2011; the HackTricks "macOS Sandbox" page, which lists check 2,
// container 4, extension issue 5, consume 6 and release 7). The argument
// blocks and results below were observed on macOS 26.7.3 x86_64 (tier 2:
// black-box, the public sandbox_extension_*, sandbox_check and
// sandbox_container_path_for_pid functions called by a probe that recorded
// what the process passed to __mac_syscall() and what came back). Each slot
// of an argument block is 64 bits wide there; Darling uses pointer-sized
// slots, so the same calls also work for its own 32-bit libsystem_sandbox
// (that 32-bit layout is Darling's own: no Apple library makes these calls
// in a 32-bit process here).
//
// Darling enforces no sandbox (approved by the maintainer 2026-12-20): every
// check allows, any path or name gets an extension, and consuming one grants
// nothing a process did not have. What is kept is the state macOS reports:
// whether a process applied a profile (held by darlingserver, shared with
// libsystem_sandbox) and the handles a sandboxed process holds.
//
// Tests: tests/src/sandbox_policy_calls.c (the calls) and
// tests/src/sandbox_extension_token.c (the public functions on top of them).

#define SANDBOX_CALL_CHECK             2
#define SANDBOX_CALL_CONTAINER         4
#define SANDBOX_CALL_EXTENSION_ISSUE   5
#define SANDBOX_CALL_EXTENSION_CONSUME 6
#define SANDBOX_CALL_EXTENSION_RELEASE 7
#define SANDBOX_CALL_PASSTHROUGH_ACCESS 12

// Extension types (the second slot of an issue call)
#define SANDBOX_EXTENSION_TYPE_FILE    0
#define SANDBOX_EXTENSION_TYPE_MACH    1
#define SANDBOX_EXTENSION_TYPE_IOKIT   2
#define SANDBOX_EXTENSION_TYPE_GENERIC 3

typedef uintptr_t sandbox_slot_t;

struct sandbox_check_args {
	int* result;              // 0: allowed (or not sandboxed), 1: denied (or sandboxed)
	sandbox_slot_t pid;
	const char* operation;    // NULL asks whether the process is sandboxed
	sandbox_slot_t filter_type;
	sandbox_slot_t filter_argument;
};

struct sandbox_issue_args {
	const char* extension_class;
	sandbox_slot_t type;
	const char* target;       // path or service name; NULL for a generic extension
	sandbox_slot_t flags;     // the caller's; bits 16 and 17 mark a target process
	char* token;              // receives the token
	sandbox_slot_t target_pid;
	sandbox_slot_t target_pidversion;
};

struct sandbox_consume_args {
	const char* token;
	sandbox_slot_t token_size; // strlen(token) + 1
	int64_t* handle;
};

struct sandbox_release_args {
	int64_t handle;
};

// QUIRK: call 12 (what sandbox_passthrough_access() sends) checks access to an
// open descriptor. Undocumented. Evidence: black-box observation on macOS
// 26.7.3 x86_64 (tier 2), calling __mac_syscall("Sandbox", 12, block)
// directly from an unsandboxed probe:
// - the mode's low three bits are the access(2) bits (R_OK 4, W_OK 2, X_OK 1)
//   and are checked against the descriptor's item with the caller's own
//   credentials: a read-only directory fails W_OK with EACCES whatever the
//   audit token says (also with a root token), a 0700 directory of the caller
//   passes with a token of another user, and the token may be NULL;
// - bit 8 (0x100) leaves those bits unchecked: everything passes, read-only
//   items included;
// - any other mode bit is EINVAL, a negative descriptor is EINVAL and a
//   descriptor that is not open is EBADF.
// Darling enforces no sandbox, so only the access check remains.
// Test: tests/src/sandbox_passthrough_access.c in darling.
#define PASSTHROUGH_ACCESS_BITS   0x7
#define PASSTHROUGH_SANDBOX_ONLY  0x100

struct sandbox_passthrough_args {
	sandbox_slot_t fd;
	sandbox_slot_t mode;
	const void* audit_token; // the process the check is for; may be NULL
};

static size_t string_length(const char* s)
{
	size_t n = 0;
	while (s[n] != '\0')
		n++;
	return n;
}

static bool process_applied_profile(int32_t pid, bool* applied)
{
	*applied = false;
	return __darling_sandbox_is_applied(pid, applied) != ESRCH;
}

static bool self_applied_profile(void)
{
	bool applied;
	return process_applied_profile((int32_t) sys_getpid(), &applied) && applied;
}

static long sandbox_check(struct sandbox_check_args* args)
{
	bool applied;

	if (args == NULL || args->result == NULL)
		return -EFAULT;
	// pid 0 is the kernel, which is never sandboxed
	if (args->pid == 0)
		applied = false;
	else if (!process_applied_profile((int32_t) args->pid, &applied))
		return -ESRCH;

	// The process' state is all there is to report: nothing is denied
	*args->result = (args->operation == NULL && applied) ? 1 : 0;
	return 0;
}

/* Extension tokens. A token has the fields macOS 26.7.3 hands out, separated
 * by ';': a 256-bit tag (64 hex digits), the type (2 hex digits), the flags,
 * the target process ID and ID version (8 hex digits each), the length of the
 * class (16 hex digits), the class, and then for a file "01", the device (8
 * hex digits), the inode (16 hex digits), "01" and the path, for a service
 * its name or I/O Registry class, and for a generic extension nothing. macOS authenticates the tag;
 * here it only tells tokens apart, as nothing is enforced. */

#define TOKEN_TAG_DIGITS 64

struct token_writer {
	char* out;
	size_t length;
};

static void put_char(struct token_writer* w, char c)
{
	w->out[w->length++] = c;
}

static void put_string(struct token_writer* w, const char* s)
{
	while (*s != '\0')
		put_char(w, *s++);
}

static void put_hex(struct token_writer* w, uint64_t value, int digits)
{
	static const char hex[] = "0123456789abcdef";
	for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
		put_char(w, hex[(value >> shift) & 0xf]);
}

static uint64_t fnv1a(uint64_t hash, const char* s, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		hash ^= (unsigned char) s[i];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

// The device and inode a file token records: the item's, or, for an item that
// does not exist yet, its folder's (as macOS 26.7.3 does); a path whose
// folder does not exist has no token (ENOENT).
static long file_identity(const char* path, darling_stat64_t* st, bool* exists)
{
	char folder[1024];
	size_t length = string_length(path), slash = 0;
	long error = sys_stat64(path, st);

	*exists = (error == 0);
	if (error != -ENOENT)
		return error;

	for (size_t i = 0; i < length; i++) {
		if (path[i] == '/')
			slash = i;
	}
	if (slash >= sizeof(folder))
		return -ENAMETOOLONG;
	for (size_t i = 0; i < slash; i++)
		folder[i] = path[i];
	folder[slash] = '\0';
	return sys_stat64(slash == 0 ? "/" : folder, st);
}

static long sandbox_extension_issue(struct sandbox_issue_args* args)
{
	darling_stat64_t st;
	bool exists = false;
	struct token_writer w;
	const char* body;
	size_t body_length;

	if (args == NULL || args->extension_class == NULL || args->token == NULL)
		return -EFAULT;

	switch (args->type) {
		case SANDBOX_EXTENSION_TYPE_FILE: {
			if (args->target == NULL)
				return -EFAULT;
			long error = file_identity(args->target, &st, &exists);
			if (error < 0)
				return error;
			break;
		}
		case SANDBOX_EXTENSION_TYPE_GENERIC:
			break;
		case SANDBOX_EXTENSION_TYPE_MACH:
		case SANDBOX_EXTENSION_TYPE_IOKIT:
			// a service name or an I/O Registry class name
			if (args->target == NULL)
				return -EFAULT;
			break;
		default:
			return -EINVAL;
	}

	// Leave room for the tag, written last
	w.out = args->token;
	w.length = TOKEN_TAG_DIGITS;
	put_char(&w, ';');
	body = w.out + w.length;
	put_hex(&w, args->type, 2);
	put_char(&w, ';');
	put_hex(&w, (uint32_t) args->flags, 8);
	put_char(&w, ';');
	put_hex(&w, (uint32_t) args->target_pid, 8);
	put_char(&w, ';');
	put_hex(&w, (uint32_t) args->target_pidversion, 8);
	put_char(&w, ';');
	put_hex(&w, string_length(args->extension_class), 16);
	put_char(&w, ';');
	put_string(&w, args->extension_class);
	if (args->type == SANDBOX_EXTENSION_TYPE_FILE) {
		put_string(&w, exists ? ";01;" : ";00;");
		put_hex(&w, (uint32_t) st.st_dev, 8);
		put_char(&w, ';');
		put_hex(&w, st.st_ino, 16);
		put_string(&w, ";01;");
		put_string(&w, args->target);
	} else if (args->type != SANDBOX_EXTENSION_TYPE_GENERIC) {
		put_char(&w, ';');
		put_string(&w, args->target);
	}
	body_length = w.out + w.length - body;
	w.out[w.length] = '\0';

	// The tag: four hashes of the rest of the token
	struct token_writer tag = { args->token, 0 };
	uint64_t hash = 0xcbf29ce484222325ULL;
	for (int i = 0; i < 4; i++) {
		hash = fnv1a(hash ^ (uint64_t) i, body, body_length);
		put_hex(&tag, hash, 16);
	}

	return 0;
}

static bool is_hex_digit(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

// A token in the form above: the tag, the type, the flags and so on up to
// the class, which must be as long as the length field says.
static bool token_valid(const char* token)
{
	static const int field_digits[] = { TOKEN_TAG_DIGITS, 2, 8, 8, 8, 16 };
	uint64_t class_length = 0;

	for (size_t f = 0; f < sizeof(field_digits) / sizeof(field_digits[0]); f++) {
		for (int i = 0; i < field_digits[f]; i++) {
			if (!is_hex_digit(token[i]))
				return false;
			if (f == 5)
				class_length = (class_length << 4) | (uint64_t) (token[i] <= '9' ? token[i] - '0' : token[i] - 'a' + 10);
		}
		token += field_digits[f];
		if (*token++ != ';')
			return false;
	}

	for (uint64_t i = 0; i < class_length; i++) {
		if (token[i] == '\0' || token[i] == ';')
			return false;
	}
	return class_length > 0 && (token[class_length] == '\0' || token[class_length] == ';');
}

/* The extensions a sandboxed process consumed: consuming a token it holds
 * again gives the same handle and needs one more release. Kept in the
 * process, as handles are per process. */

#define MAX_CONSUMED 256

struct consumed_extension {
	char tag[TOKEN_TAG_DIGITS];
	int64_t handle;
	uint64_t uses;
};

static struct consumed_extension consumed[MAX_CONSUMED];
static size_t consumed_count;
static int64_t next_handle = 1;
static int consumed_lock_word;

static void consumed_lock(void)
{
	while (__atomic_exchange_n(&consumed_lock_word, 1, __ATOMIC_ACQUIRE) != 0)
		;
}

static void consumed_unlock(void)
{
	__atomic_store_n(&consumed_lock_word, 0, __ATOMIC_RELEASE);
}

static bool tag_equal(const char* a, const char* b)
{
	for (int i = 0; i < TOKEN_TAG_DIGITS; i++) {
		if (a[i] != b[i])
			return false;
	}
	return true;
}

static long sandbox_extension_consume(struct sandbox_consume_args* args)
{
	long result = 0;

	if (args == NULL || args->token == NULL || args->handle == NULL)
		return -EFAULT;
	if (!token_valid(args->token))
		return -EINVAL;

	// A process that is not sandboxed gets handle 0 for every token (as on macOS 26.7.3)
	if (!self_applied_profile()) {
		*args->handle = 0;
		return 0;
	}

	consumed_lock();
	for (size_t i = 0; i < consumed_count; i++) {
		if (tag_equal(consumed[i].tag, args->token)) {
			consumed[i].uses++;
			*args->handle = consumed[i].handle;
			goto out;
		}
	}
	if (consumed_count == MAX_CONSUMED) {
		result = -ENOMEM;
		goto out;
	}
	for (int i = 0; i < TOKEN_TAG_DIGITS; i++)
		consumed[consumed_count].tag[i] = args->token[i];
	consumed[consumed_count].handle = next_handle++;
	consumed[consumed_count].uses = 1;
	*args->handle = consumed[consumed_count].handle;
	consumed_count++;
out:
	consumed_unlock();
	return result;
}

static long sandbox_extension_release(struct sandbox_release_args* args)
{
	long result = -EINVAL;

	if (args == NULL)
		return -EFAULT;

	// Releasing any handle succeeds in a process that is not sandboxed, and
	// releasing handle 0 (what such a process got) succeeds in any process
	if (args->handle == 0 || !self_applied_profile())
		return 0;

	consumed_lock();
	for (size_t i = 0; i < consumed_count; i++) {
		if (consumed[i].handle == args->handle) {
			if (--consumed[i].uses == 0)
				consumed[i] = consumed[--consumed_count];
			result = 0;
			break;
		}
	}
	consumed_unlock();
	return result;
}

#define LINUX_AT_EACCESS_FLAG 0x200
#define LINUX_AT_EMPTY_PATH_FLAG 0x1000

static long sandbox_passthrough_access(struct sandbox_passthrough_args* args)
{
	darling_stat64_t st;
	intptr_t fd;
	long error;

	if (args == NULL)
		return -EFAULT;
	fd = (intptr_t) args->fd;
	if (fd < 0 || fd > INT32_MAX)
		return -EINVAL;
	if (args->mode & ~(sandbox_slot_t) (PASSTHROUGH_ACCESS_BITS | PASSTHROUGH_SANDBOX_ONLY))
		return -EINVAL;

	error = sys_fstat64((int) fd, &st);
	if (error < 0)
		return error;

	if ((args->mode & PASSTHROUGH_SANDBOX_ONLY) || (args->mode & PASSTHROUGH_ACCESS_BITS) == 0)
		return 0;

	// faccessat2 (syscall 439 on the Linux ABIs Darling supports) tests the
	// effective credentials of the descriptor's own item
	error = LINUX_SYSCALL(439, (int) fd, "", (int) (args->mode & PASSTHROUGH_ACCESS_BITS),
		LINUX_AT_EACCESS_FLAG | LINUX_AT_EMPTY_PATH_FLAG);
	if (error < 0)
		return errno_linux_to_bsd(error);
	return 0;
}

long sandbox_policy_call(int call, void* arg)
{
	switch (call) {
		case SANDBOX_CALL_CHECK:
			return sandbox_check(arg);
		case SANDBOX_CALL_EXTENSION_ISSUE:
			return sandbox_extension_issue(arg);
		case SANDBOX_CALL_EXTENSION_CONSUME:
			return sandbox_extension_consume(arg);
		case SANDBOX_CALL_EXTENSION_RELEASE:
			return sandbox_extension_release(arg);
		case SANDBOX_CALL_PASSTHROUGH_ACCESS:
			return sandbox_passthrough_access(arg);
		case SANDBOX_CALL_CONTAINER:
			// No process has an app container (macOS 26.7.3 answers ENOTSUP
			// for a process without one, sandboxed or not)
		default:
			// QUIRK: an unsupported call fails with ENOTSUP; see
			// sys___mac_syscall
			return -ENOTSUP;
	}
}
