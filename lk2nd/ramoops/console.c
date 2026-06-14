// SPDX-License-Identifier: BSD-3-Clause
/*
 * Persistent (ramoops-compatible) console for early bring-up debugging.
 *
 * Mirrors lk's console output into a Linux "persistent_ram" buffer at a fixed
 * physical address. The buffer survives a warm reboot, so after lk2nd reboots
 * (e.g. back to fastboot) the log can be read from Linux via ramoops/pstore
 * (/sys/fs/pstore/console-ramoops).
 *
 * Enable by defining LK2ND_RAMOOPS_CONSOLE_BASE (and optionally _SIZE) for the
 * target. Point your Linux ramoops "reg" at the same region with ecc-size = 0
 * and console-size = LK2ND_RAMOOPS_CONSOLE_SIZE. The on-RAM layout matches
 * Linux's struct persistent_ram_buffer (no ECC):
 *
 *     u32 sig ("DBGC"); u32 start; u32 size; u8 data[];
 *
 * lk2nd_console_init()/_putc() override the weak stubs in
 * platform/msm_shared/debug.c. _init() is called from target_init() (after the
 * MMU is up), maps the region, and seeds it with whatever has been logged so
 * far this boot via log_copy(); _putc() then appends every later character.
 */

#include <debug.h>
#include <platform/debug.h>
#include <stdint.h>

#ifdef LK2ND_RAMOOPS_CONSOLE_BASE

#include <lk2nd/util/mmu.h>

#ifndef LK2ND_RAMOOPS_CONSOLE_SIZE
#define LK2ND_RAMOOPS_CONSOLE_SIZE	(256 * 1024)
#endif

/* Shared pstore persistent_ram header: struct pram_buf, "DBGC" sig. */
#include "ramoops.h"

/*
 * Linux carves this 0x40000 ramoops region (qcom-msm7630-htc-speedy.dts) into
 * dump (record-size 0x1000) + console + pmsg (0x2000), laid out in that order.
 * The *console* zone -- what /sys/fs/pstore/console-ramoops reads -- therefore
 * sits at base + (region - console - pmsg), NOT at the region base.
 *
 * IMPORTANT: ramoops runs every zone size through rounddown_pow_of_two()
 * (fs/pstore/ram.c). The DT *asks* for a 0x30000 console, but 0x30000 is not a
 * power of two, so Linux silently uses 0x20000 and the leftover (0x1E000)
 * becomes 30 dump records. These constants MUST match Linux's *effective*
 * (post-rounddown) layout -- i.e. powers of two; keep the DT console-size at
 * 0x20000 too so source and hardware agree. Verified via /proc/iomem:
 *   2fc00000-2fc1dfff  ramoops:dmesg    (30 x 0x1000)
 *   2fc1e000-2fc3dfff  ramoops:console  (0x20000)  <- zone base 0x2FC1E000
 *   2fc3e000-2fc3ffff  ramoops:pmsg     (0x2000)
 */
#define RAMOOPS_CONSOLE_ZONE_SIZE	0x20000u
#define RAMOOPS_PMSG_SIZE		0x2000u
#define RAMOOPS_DUMP_SIZE \
	(LK2ND_RAMOOPS_CONSOLE_SIZE - RAMOOPS_CONSOLE_ZONE_SIZE - RAMOOPS_PMSG_SIZE)
#define RAMOOPS_CONSOLE_ZONE_BASE \
	(LK2ND_RAMOOPS_CONSOLE_BASE + RAMOOPS_DUMP_SIZE)

/* Live mirror targets the Linux *console* zone (0x2FC1E000), so it surfaces as
 * /sys/fs/pstore/console-ramoops-0 after a warm reboot -- NOT the region base,
 * which is the dump zone Linux re-frames and zaps. */
#define PRAM		((volatile struct pram_buf *)(uintptr_t)RAMOOPS_CONSOLE_ZONE_BASE)
#define PRAM_DATA	((void *)(uintptr_t)(RAMOOPS_CONSOLE_ZONE_BASE + sizeof(struct pram_buf)))
#define PRAM_DATA_SIZE	(RAMOOPS_CONSOLE_ZONE_SIZE - sizeof(struct pram_buf))

static bool console_ready;

void lk2nd_console_init(void)
{
	uint32_t n;
	const char *fail;

	/*
	 * The platform statically maps this region write-through
	 * (RAMCONSOLE_MEMORY in platform/msm7x30/platform.c), so it is already
	 * writable and DRAM-coherent. We still try the dynamic map as a sanity
	 * check, but treat a decline as a non-fatal WARNING and proceed: on msm7x30
	 * it false-fails ("outside of RAM?") because the dynamic mapper re-checks
	 * smem's *usable*-DDR banks, which exclude this reserved region. The static
	 * write-through map plus the reboot-flush fallback have us covered.
	 */
	fail = lk2nd_mmu_try_map_ram_dynamic(LK2ND_RAMOOPS_CONSOLE_BASE,
					     LK2ND_RAMOOPS_CONSOLE_SIZE);
	if (fail)
		dprintf(CRITICAL, "WARNING: ramoops-console dynamic map declined (%s); "
				  "using static write-through map + reboot-flush fallback\n",
			fail);

	PRAM->sig = PERSISTENT_RAM_SIG;

	/* Seed the buffer with whatever has been logged so far this boot. */
	n = log_copy(PRAM_DATA);
	if (n > PRAM_DATA_SIZE)
		n = PRAM_DATA_SIZE;
	PRAM->size = n;
	PRAM->offt = (n >= PRAM_DATA_SIZE) ? 0 : n;

	console_ready = true;
}

void lk2nd_console_putc(char c)
{
	volatile struct pram_buf *prb = PRAM;

	if (!console_ready)
		return;

	prb->data[prb->offt] = (uint8_t)c;
	if (++prb->offt >= PRAM_DATA_SIZE)
		prb->offt = 0;
	if (prb->size < PRAM_DATA_SIZE)
		prb->size++;
}

/* Write the whole lk debug log as one pram_buf record at `base`, linearising the
 * circular log via log_copy(); `cap` bounds the usable data bytes. */
static void ramoops_write_log(uintptr_t base, uint32_t cap)
{
	volatile struct pram_buf *p = (volatile struct pram_buf *)base;
	uint32_t n = log_copy((void *)(base + sizeof(struct pram_buf)));

	if (n > cap)
		n = cap;
	p->sig  = PERSISTENT_RAM_SIG;
	p->size = n;
	p->offt = n;
}

/*
 * Commit the Linux console zone before a (warm) reboot so the log survives and is
 * readable from Linux: on the next boot ramoops sees the "DBGC" sig at
 * RAMOOPS_CONSOLE_ZONE_BASE (0x2FC1E000), copies it to the old log, and exposes
 * it as /sys/fs/pstore/console-ramoops-0. Raw fallback without pstore:
 * `memcat 0x2FC1E00C` (zone base + sizeof(struct pram_buf)).
 *
 * With the live mirror up, the zone already holds the full rolling log with a
 * valid header + per-char size, so we just need a barrier. We only fall back to a
 * one-shot log_copy() flush when the mirror never came up (e.g. an early hang
 * before lk2nd_console_init()) -- otherwise that flush would clobber the richer
 * live ring with just lk's last 32 KB.
 *
 * Either way, do NOT write the region base (0x2FC00000): that is the *dump* zone,
 * which Linux re-frames into 4 KB records and zaps on boot, destroying any
 * continuous log written there (the "repeated DBGC + zeros" we used to see).
 */
void lk2nd_ramoops_dump_log(void)
{
	if (!console_ready)
		ramoops_write_log(RAMOOPS_CONSOLE_ZONE_BASE,
				  RAMOOPS_CONSOLE_ZONE_SIZE - sizeof(struct pram_buf));

	/* DRAM is mapped write-through, so the log + headers are already in DRAM;
	 * the dsb just drains the write buffer before the reset that follows --
	 * Linux reads DRAM after the warm reboot. */
	__asm__ volatile("dsb" ::: "memory");
}

#endif /* LK2ND_RAMOOPS_CONSOLE_BASE */
