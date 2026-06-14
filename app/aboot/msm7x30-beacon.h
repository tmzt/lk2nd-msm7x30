/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * msm7x30-beacon.h -- inline-asm port of the kernel's
 * arch/arm/kernel/head-msm7x30-beacon.h, for use at lk2nd's jump to Linux.
 *
 * Same sequence as the kernel beacon (PCOM gp10 enable + 3x LED_DRV2
 * button-backlight flashes via SSBI6, with I-cache save/disable/restore),
 * but wrapped as a C macro so it can be dropped into aboot.c right before
 * the kernel entry(). The per-half-flash delay is a macro parameter:
 * pass HALF the kernel's value so lk2nd's flashes run visibly faster --
 * seeing 3 fast flashes (lk2nd) followed by 3 slower ones (kernel stext)
 * confirms the handoff reached the image.
 *
 * Invoke with the MMU and caches OFF (lk2nd's boot_linux does
 * arch_disable_cache + arch_disable_mmu just before entry): MMIO is then
 * physical and the busy loops run at the slow pre-cache rate they're sized
 * for, exactly like the kernel's pre-MMU stext context.
 *
 * Registers (matching the kernel asm): r0 SSBI base, r1 scratch, r3 saved
 * SCTLR, r4 PCOM base / flash counter, r5 gcc_ipc / poll-delay counter,
 * r6 PCOM poll-timeout. r2 is deliberately left untouched. All clobbered
 * regs are declared so gcc spills around the block.
 *
 * Numeric labels are in the 1100/1200 ranges (a single instantiation, so
 * no collisions); GNU-as resolves the f/b refs within the block.
 */
#ifndef MSM7X30_BEACON_H
#define MSM7X30_BEACON_H

#define MSM7X30_BEACON_STR_(x)	#x
#define MSM7X30_BEACON_STR(x)	MSM7X30_BEACON_STR_(x)

#define MSM7X30_BEACON(DELAY) __asm__ volatile(				\
	/* --- save SCTLR, drop I-bit so the delay loops run slow --- */	\
	"mrc	p15, 0, r3, c1, c0, 0\n"	/* save SCTLR -> r3 */	\
	"bic	r1, r3, #0x1000\n"		/* I = 0 (bit 12) */	\
	"mcr	p15, 0, r1, c1, c0, 0\n"				\
	"mcr	p15, 0, r1, c7, c5, 4\n"	/* ISB */		\
	/* --- PCOM_VREG_SWITCH(gp10=35, enable=1) via the modem --- */	\
	"mov	r4, #0x00400000\n"		/* PCOM base (SMEM) */	\
	"mov	r5, #0xC0000000\n"					\
	"orr	r5, r5, #0x180000\n"					\
	"orr	r5, r5, #0x2000\n"		/* r5 = gcc_ipc 0xC0182000 */ \
	"mov	r6, #0x10000000\n"		/* ~12s poll budget */	\
	"1201:\n"							\
	"ldr	r1, [r4, #0x14]\n"		/* PCOM_MDM_STATUS */	\
	"cmp	r1, #1\n"			/* PCOM_READY */	\
	"beq	1202f\n"						\
	"subs	r6, r6, #1\n"						\
	"bne	1201b\n"						\
	"b	1209f\n"			/* modem quiet -> skip */ \
	"1202:\n"							\
	"mov	r1, #30\n"			/* PCOM_VREG_SWITCH */	\
	"str	r1, [r4, #0x00]\n"		/* APP_COMMAND */	\
	"mov	r1, #35\n"			/* PCOM_VREG_GP10 */	\
	"str	r1, [r4, #0x08]\n"		/* APP_DATA1 */		\
	"mov	r1, #1\n"			/* enable */		\
	"str	r1, [r4, #0x0C]\n"		/* APP_DATA2 */		\
	"mov	r1, #0x40\n"			/* BIT(6) doorbell */	\
	"str	r1, [r5, #0x08]\n"		/* gcc_ipc+0x08 kick */	\
	"mov	r6, #0x10000000\n"					\
	"1203:\n"							\
	"ldr	r1, [r4, #0x00]\n"					\
	"cmp	r1, #1\n"			/* PCOM_CMD_DONE */	\
	"beq	1204f\n"						\
	"subs	r6, r6, #1\n"						\
	"bne	1203b\n"						\
	"b	1209f\n"						\
	"1204:\n"							\
	"mov	r1, #0\n"			/* PCOM_CMD_IDLE */	\
	"str	r1, [r4, #0x00]\n"		/* release mailbox */	\
	"1209:\n"							\
	/* --- 3x LED_DRV2 (PMIC reg 0x133, COMMON layout) flashes --- */ \
	"mov	r0, #0xAD000000\n"					\
	"orr	r0, r0, #0x900000\n"		/* r0 = SSBI6 0xAD900000 */ \
	"ldr	r1, [r0, #0x1C]\n"		/* MODE2: addr[15:8]=0x01 */ \
	"bic	r1, r1, #0x7F0\n"					\
	"orr	r1, r1, #0x010\n"					\
	"str	r1, [r0, #0x1C]\n"					\
	"mov	r4, #3\n"			/* flash counter */	\
	"1100:\n"							\
	"mov	r5, #0x40000\n"			/* READY poll (ON) */	\
	"1101:\n"							\
	"ldr	r1, [r0, #0x14]\n"					\
	"tst	r1, #2\n"			/* READY (bit 1) */	\
	"bne	1102f\n"						\
	"subs	r5, r5, #1\n"						\
	"bne	1101b\n"						\
	"b	1109f\n"						\
	"1102:\n"							\
	"mov	r1, #0x330000\n"		/* LED_DRV2 low byte 0x33 */ \
	"orr	r1, r1, #0xF8\n"		/* ON: 0xF8 (max) */	\
	"str	r1, [r0, #0x08]\n"		/* SSBI2_CMD */		\
	"mov	r5, #0x40000\n"			/* BUSY clear poll */	\
	"1103:\n"							\
	"ldr	r1, [r0, #0x14]\n"					\
	"tst	r1, #1\n"			/* MCHN_BUSY (bit 0) */	\
	"beq	1104f\n"						\
	"subs	r5, r5, #1\n"						\
	"bne	1103b\n"						\
	"1104:\n"							\
	"mov	r5, #" MSM7X30_BEACON_STR(DELAY) "\n" /* ON delay */	\
	"1105:\n"							\
	"subs	r5, r5, #1\n"						\
	"bne	1105b\n"						\
	"mov	r5, #0x40000\n"			/* READY poll (OFF) */	\
	"1106:\n"							\
	"ldr	r1, [r0, #0x14]\n"					\
	"tst	r1, #2\n"						\
	"bne	1107f\n"						\
	"subs	r5, r5, #1\n"						\
	"bne	1106b\n"						\
	"b	1109f\n"						\
	"1107:\n"							\
	"mov	r1, #0x330000\n"		/* LED_DRV2 = OFF */	\
	"str	r1, [r0, #0x08]\n"					\
	"mov	r5, #0x40000\n"			/* BUSY clear (ignore) */ \
	"1108:\n"							\
	"ldr	r1, [r0, #0x14]\n"					\
	"tst	r1, #1\n"						\
	"beq	1110f\n"						\
	"subs	r5, r5, #1\n"						\
	"bne	1108b\n"						\
	"b	1110f\n"						\
	"1109:\n"			/* partial-flash early-exit */	\
	"1110:\n"							\
	"mov	r5, #" MSM7X30_BEACON_STR(DELAY) "\n" /* OFF delay */	\
	"1111:\n"							\
	"subs	r5, r5, #1\n"						\
	"bne	1111b\n"						\
	"subs	r4, r4, #1\n"						\
	"bne	1100b\n"						\
	/* --- restore MODE2 upper-address = 0, then SCTLR --- */	\
	"ldr	r1, [r0, #0x1C]\n"					\
	"bic	r1, r1, #0x7F0\n"					\
	"str	r1, [r0, #0x1C]\n"					\
	"mcr	p15, 0, r3, c1, c0, 0\n"	/* restore SCTLR */	\
	"mcr	p15, 0, r3, c7, c5, 4\n"	/* ISB */		\
	: : : "r0", "r1", "r3", "r4", "r5", "r6", "cc", "memory")

#endif /* MSM7X30_BEACON_H */
