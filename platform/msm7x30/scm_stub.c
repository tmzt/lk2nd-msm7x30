/*
 * Minimal SCM stubs for msm7x30 (HTC Speedy).
 *
 * msm7x30 has Monitor mode but no secure-world monitor firmware loaded, so any
 * `smc` instruction traps to a non-existent monitor vector and runs garbage.
 * The modern shared app/aboot, kernel/main and smem only reference a handful of
 * scm helpers for symbol resolution -- none of the actual secure-world calls are
 * meaningful here. So we build this in place of platform/msm_shared/scm.c (see
 * platform/msm7x30/rules.mk) and provide no-op versions of ONLY the symbols that
 * are actually linked. Add more stubs as the linker reports undefined refs; do
 * NOT pull in the real scm.c (it issues `smc`).
 */
#include <stdbool.h>
#include <sys/types.h>
#include <debug.h>
#include <scm.h>

bool is_secure_boot_enable(void)
{
	/* Non-secure device for bring-up: no secure boot, no fuse smc. */
	return false;
}

void scm_elexec_call(paddr_t kernel_entry, paddr_t dtb_offset)
{
	/* Secure-monitor kernel handoff -- unavailable without a monitor. Not
	 * reached during bring-up (no boot image); present only to satisfy the
	 * link. A real msm7x30 boot would jump to the kernel non-secure instead. */
	(void)kernel_entry;
	(void)dtb_offset;
}
