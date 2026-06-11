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
 * dump (record-size 0x1000) + console (0x30000) + pmsg (0x2000). The dump zones
 * are laid out FIRST, so the *console* zone -- what /sys/fs/pstore/console-ramoops
 * reads -- sits at base + (region - console - pmsg), NOT at the region base.
 */
#define RAMOOPS_CONSOLE_ZONE_SIZE	0x30000u
#define RAMOOPS_PMSG_SIZE		0x2000u
#define RAMOOPS_DUMP_SIZE \
	(LK2ND_RAMOOPS_CONSOLE_SIZE - RAMOOPS_CONSOLE_ZONE_SIZE - RAMOOPS_PMSG_SIZE)
#define RAMOOPS_CONSOLE_ZONE_BASE \
	(LK2ND_RAMOOPS_CONSOLE_BASE + RAMOOPS_DUMP_SIZE)

#define PRAM		((volatile struct pram_buf *)(uintptr_t)LK2ND_RAMOOPS_CONSOLE_BASE)
#define PRAM_DATA	((void *)(uintptr_t)(LK2ND_RAMOOPS_CONSOLE_BASE + sizeof(struct pram_buf)))
#define PRAM_DATA_SIZE	(LK2ND_RAMOOPS_CONSOLE_SIZE - sizeof(struct pram_buf))

static bool console_ready;

void lk2nd_console_init(void)
{
	uint32_t n;

	if (!lk2nd_mmu_map_ram_dynamic("ramoops-console",
				       LK2ND_RAMOOPS_CONSOLE_BASE,
				       LK2ND_RAMOOPS_CONSOLE_SIZE))
		return;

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
 * Flush the *entire* lk debug log into the ramoops region before a (warm) reboot
 * so it survives and is readable from Linux regardless of where we stopped --
 * even before lk2nd_console_init() ran (early hangs). Write it to BOTH spots so
 * one survives: the Linux console zone (-> pstore /sys/fs/pstore/console-ramoops-0)
 * and the region base (raw `memcat 0x2FC00000` fallback, where we used to drop
 * breadcrumbs). Both use the same pram_buf header.
 */
void lk2nd_ramoops_dump_log(void)
{
	ramoops_write_log(RAMOOPS_CONSOLE_ZONE_BASE,
			  RAMOOPS_CONSOLE_ZONE_SIZE - sizeof(struct pram_buf));
	ramoops_write_log(LK2ND_RAMOOPS_CONSOLE_BASE,
			  RAMOOPS_DUMP_SIZE - sizeof(struct pram_buf));

	/* Region is mapped cached (part of the DRAM section), so commit the log +
	 * headers to DRAM before the reset that follows -- Linux reads DRAM after
	 * the warm reboot. */
	__asm__ volatile("dsb" ::: "memory");
}

#endif /* LK2ND_RAMOOPS_CONSOLE_BASE */
