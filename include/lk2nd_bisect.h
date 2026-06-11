/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Bring-up bisect helpers for msm7x30 (HTC Speedy).
 *
 * LK2ND_BUZZ()          - steady-on PM8058 vibrator over SSBI (held to feel).
 * LK2ND_REBOOT()        - inline proc_comm PCOM_RESET_CHIP to HBOOT *fastboot*.
 * LK2ND_REBOOT_NORMAL() - same, but a *normal* reboot (not fastboot), so a fault
 *                         (which reboots normally) is distinguishable from a
 *                         probe that was reached (which goes to fastboot).
 *
 * All addresses are 1:1 mapped, so the SAME values work pre- and post-MMU:
 *   SSBI2 CMD=0xAD900008 STATUS=0xAD900014 ; SMEM 0x00400000 (APP_COMMAND),
 *   +8 APP_DATA1, +0x14 MDM_STATUS ; A2M doorbell 0xC0182008 bit 6.
 * Reboot reasons (downstream pm.c): 0x77665500 = bootloader/fastboot,
 *   0x77665501 = normal.
 *
 * No-ops unless LK2ND_INIT_REBOOT_TO_FASTBOOT is defined.
 */
#ifndef __LK2ND_BISECT_H
#define __LK2ND_BISECT_H

#include <debug.h>

/* Flush the full lk debug log into the ramoops persistent_ram buffer (with a
 * valid header) right before a warm reboot, so the whole boot log is readable
 * from Linux via devmem 0x2FC0000C. Defined in lk2nd/ramoops/console.c. */
void lk2nd_ramoops_dump_log(void);

#ifdef LK2ND_INIT_REBOOT_TO_FASTBOOT

/* Set the motor ON and leave it -- only a steady drive registers in C on this
 * hardware (toggling it off/on does not take). Held with a delay to be felt. */
#define LK2ND_BUZZ() do {						\
	volatile unsigned *const _cmd  = (volatile unsigned *)0xAD900008;	\
	volatile unsigned *const _stat = (volatile unsigned *)0xAD900014;	\
	volatile unsigned _i;						\
	unsigned _to;							\
	for (_to = 100000; _to && !(*_stat & 0x02); _to--)		\
		;							\
	*_cmd = (0x4Au << 16) | 0x90u;	/* VIB_DRV = on, leave it on */	\
	for (_i = 0; _i < 60000000; _i++)	/* hold so it's felt */	\
		;							\
} while (0)

#define LK2ND_REBOOT_REASON(_reason) do {				\
	lk2nd_ramoops_dump_log();	/* full lk log -> ramoops before we reset */	\
	volatile unsigned *const _mdm  = (volatile unsigned *)0x00400014;	\
	volatile unsigned *const _ad1  = (volatile unsigned *)0x00400008;	\
	volatile unsigned *const _acmd = (volatile unsigned *)0x00400000;	\
	volatile unsigned *const _door = (volatile unsigned *)0xC0182008;	\
	while (*_mdm != 1)	/* wait MDM_STATUS == PCOM_READY */	\
		;							\
	*_ad1  = (_reason);	/* APP_DATA1 = restart reason */	\
	*_acmd = 3u;		/* APP_COMMAND = PCOM_RESET_CHIP */	\
	*_door = (1u << 6);	/* ring the modem (GCC A2M doorbell) */	\
	for (;;)							\
		;							\
} while (0)

#define LK2ND_REBOOT()        LK2ND_REBOOT_REASON(0x77665500u)	/* fastboot */
#define LK2ND_REBOOT_NORMAL() LK2ND_REBOOT_REASON(0x77665501u)	/* normal */

/*
 * Arm the ARM9 reset as a "deadman" and KEEP RUNNING: the modem doesn't pull us
 * down immediately -- the CPU executes for a while after the doorbell. So arm it
 * once at the very start of boot, then drop LK2ND_MARK() breadcrumbs through
 * init; whatever the last marker is when the ARM9 finally resets us (even mid-
 * hang) is where we stopped. RAM survives the reset, so read it from Linux.
 */
#define LK2ND_DEADMAN() do {						\
	volatile unsigned *const _mdm  = (volatile unsigned *)0x00400014;	\
	volatile unsigned *const _ad1  = (volatile unsigned *)0x00400008;	\
	volatile unsigned *const _acmd = (volatile unsigned *)0x00400000;	\
	volatile unsigned *const _door = (volatile unsigned *)0xC0182008;	\
	while (*_mdm != 1)	/* wait MDM_STATUS == PCOM_READY */	\
		;							\
	*_ad1  = 0x77665500u;	/* fastboot reason */			\
	*_acmd = 3u;		/* PCOM_RESET_CHIP */			\
	*_door = (1u << 6);	/* ring the modem -- no spin, run on */	\
} while (0)

#define LK2ND_BUZZ_AND_REBOOT()        do { LK2ND_BUZZ(); LK2ND_REBOOT(); } while (0)
#define LK2ND_BUZZ_AND_REBOOT_NORMAL() do { LK2ND_BUZZ(); LK2ND_REBOOT_NORMAL(); } while (0)

/*
 * Markers now go through dprintf(), so they land in the lk debug log buffer
 * interleaved with lk's own messages and get flushed to the ramoops
 * persistent_ram buffer at reboot via lk2nd_ramoops_dump_log(). Read the whole
 * log from Linux: devmem 0x2FC0000C onward (ASCII). No more direct scribbling of
 * the buffer, so the live lk2nd ramoops console and the markers no longer fight.
 */
#define LK2ND_LOG_ADDR 0x2FC00000u
#define LK2ND_MARK(s)     dprintf(CRITICAL, "%s\n", (s))
#define LK2ND_MARKX(s, v) dprintf(CRITICAL, "%s%08x\n", (s), (unsigned)(v))

#else
#define LK2ND_BUZZ()                   do { } while (0)
#define LK2ND_MARKX(s, v)              do { (void)(s); (void)(v); } while (0)
#define LK2ND_REBOOT()                 do { } while (0)
#define LK2ND_REBOOT_NORMAL()          do { } while (0)
#define LK2ND_BUZZ_AND_REBOOT()        do { } while (0)
#define LK2ND_BUZZ_AND_REBOOT_NORMAL() do { } while (0)
#define LK2ND_DEADMAN()                do { } while (0)
#define LK2ND_MARK(s)                  do { (void)(s); } while (0)
#define LK2ND_LOG_ADDR                 0x2FC3FF00u
#endif

#endif /* __LK2ND_BISECT_H */
