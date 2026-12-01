/* xnu's objc breakpoint helper installs a per-process breakpoint assist; Darling has no kernel to
 * assist, so the call is accepted and ignored. The arity follows the kernel entry (adr, ctl). */

#include <stdint.h>

__attribute__ ((visibility ("default")))
int
objc_bp_assist_cfg_np(uint64_t adr, uint64_t ctl)
{
	return 0;
}
