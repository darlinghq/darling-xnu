#include <darling/emulation/xnu_syscall/bsd/impl/audit/audit_addr.h>

#include <libsimple/lock.h>

// The session flags of the public <bsm/audit_session.h>, which is not in this source tree.
#ifndef AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS
#define AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS 0x0010
#define AU_SESSION_FLAG_HAS_TTY            0x0020
#define AU_SESSION_FLAG_HAS_CONSOLE_ACCESS 0x2000
#endif

#include <darling/emulation/conversion/errno.h>
#include <darling/emulation/conversion/duct_errno.h>

#include <darling/emulation/xnu_syscall/bsd/impl/unistd/geteuid.h>
#include <darling/emulation/xnu_syscall/bsd/impl/misc/getentropy.h>

#define min(a, b) ((a < b) ? a : b)

extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);

// global variable because we need to inherit this across child processes
// LaunchServices aborts if SessionGetInfo(callerSecuritySession) returns noSecuritySession (0), so the initial session
// has a real, non-sentinel id and the access flags a login session has.
static auditinfo_addr_t info = {
	.ai_auid = AU_DEFAUDITID,
	.ai_mask = {0},
	.ai_termid = { .at_type = AU_IPv4 },
	.ai_asid = 100000,
	.ai_flags = AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS | AU_SESSION_FLAG_HAS_CONSOLE_ACCESS | AU_SESSION_FLAG_HAS_TTY,
};
// should be a rw lock but *shrug*
static libsimple_lock_t info_lock = LIBSIMPLE_LOCK_INITIALIZER;

// BSM audit condition, as auditon(2)'s GETCOND/SETCOND report it. Darling
// never writes audit records, so it starts out and stays AUC_DISABLED unless a
// caller sets it.
static int audit_condition = AUC_DISABLED;

long sys_getaudit_addr(struct auditinfo_addr* auditinfo_addr, int length) {
	libsimple_lock_lock(&info_lock);

	memcpy(auditinfo_addr, &info, min(length, sizeof(auditinfo_addr_t)));

	libsimple_lock_unlock(&info_lock);
	return 0;
};

long sys_setaudit_addr(struct auditinfo_addr* auditinfo_addr, int length) {
	libsimple_lock_lock(&info_lock);

	memcpy(&info, auditinfo_addr, min(length, sizeof(auditinfo_addr_t)));

	if (info.ai_asid == AU_ASSIGN_ASID) {
		// generate a valid non-sentinel session ID
		do {
			sys_getentropy(&info.ai_asid, sizeof(info.ai_asid));
		} while (info.ai_asid == AU_DEFAUDITSID || info.ai_asid == AU_ASSIGN_ASID || info.ai_asid == (au_asid_t)-2);
	}

	libsimple_lock_unlock(&info_lock);
	return 0;
};

long audit_session_lookup(au_asid_t asid, struct auditinfo_addr* out) {
	long ret = -EINVAL;

	libsimple_lock_lock(&info_lock);
	// darlingserver stamps every audit token with asid 0 while the initial session has another id, so asid 0
	// answers with the caller's own session.
	if (asid == info.ai_asid || asid == AU_DEFAUDITSID) {
		memcpy(out, &info, sizeof(auditinfo_addr_t));
		out->ai_asid = asid;
		ret = 0;
	}
	libsimple_lock_unlock(&info_lock);
	return ret;
}

void audit_session_set_mask(au_mask_t mask) {
	libsimple_lock_lock(&info_lock);
	info.ai_mask = mask;
	libsimple_lock_unlock(&info_lock);
}

void audit_session_set_auid(au_id_t auid) {
	libsimple_lock_lock(&info_lock);
	info.ai_auid = auid;
	libsimple_lock_unlock(&info_lock);
}

void audit_session_set_condition(int condition) {
	libsimple_lock_lock(&info_lock);
	audit_condition = condition;
	libsimple_lock_unlock(&info_lock);
}

int audit_session_get_condition(void) {
	libsimple_lock_lock(&info_lock);
	int condition = audit_condition;
	libsimple_lock_unlock(&info_lock);
	return condition;
}
