// SPDX-License-Identifier: BSD-3-Clause
/*
 * MDP4 MDDI command-mode scanout for msm7x30 (HTC Speedy, Novatec NT35582).
 *
 * M1 ("reuse HBOOT's live panel"): HBOOT has already powered and initialised
 * the panel, brought the MDDI link up and left the MDP/MDDI clocks running --
 * the same state mainline Linux starts from. So we do NOT touch panel power,
 * the DCS init sequence or the MDDI host link here; we just route MDP4 -> MDDI,
 * program the RGB1 -> OVLP0 -> DMA_P -> MDDI scanout for our framebuffer and
 * kick a frame (busy-poll). Command-mode: the panel client streams the pushed
 * frame into its own RAM, so one kick == one visible update.
 *
 * Forked from the legacy platform/msm_shared/mdp4.c (DSI/LCDC) -- the MDDI path
 * shares no register sequence with it, so it lives here and can be recombined
 * later. Register map + sequence ported from the mainline msm7x30 driver
 * (drivers/video/fbdev/msm/mdp4_{mddi,overlay}.c + mdp4_hw.h),
 * Copyright (C) 2025 Timothy Meade <zt.tmzt@gmail.com>.
 */

#include <arch/ops.h>
#include <debug.h>
#include <reg.h>
#include <string.h>
#include <platform.h>
#include <platform/timer.h>
#include <dev/fbcon.h>
#include <target/display.h>

/* MDP4 register window. Matches MSM_MDP_BASE1 (mddi_hw.h) for MDP4=1. */
#define MDP4_MMIO_BASE			0xA3F00000

/*
 * Framebuffer in DRAM. The ~750 KiB RGB565 fb is too large for lk's small heap,
 * and MDP4 DMAs from a physical address, so use the target's fixed reserved
 * region (LCDC_FB_ADDR, 0x08008000 on HTC Speedy) rather than memalign().
 */
#ifndef LCDC_FB_ADDR
#define LCDC_FB_ADDR			0x08008000
#endif

#define mdp4_wr(reg, val)		writel((val), MDP4_MMIO_BASE + (reg))
#define mdp4_rd(reg)			readl(MDP4_MMIO_BASE + (reg))

/* ---- MDP4 register map (ported from mainline mdp4_hw.h) ------------------ */
/* top level */
#define REG_MDP4_VERSION		0x00000
#define REG_MDP4_OVLP0_KICK		0x00004
#define REG_MDP4_DISP_INTF_SEL		0x00038
#define REG_MDP4_RD_REQ			0x0004c
#define REG_MDP4_INTR_ENABLE		0x00050
#define REG_MDP4_INTR_STATUS		0x00054
#define REG_MDP4_INTR_CLEAR		0x00058
#define REG_MDP4_PORTMAP_MODE		0x00070
#define REG_MDP4_MDDI_PARAM_WR_SEL	0x00090
#define REG_MDP4_MDDI_PARAM		0x00094
#define REG_MDP4_MDDI_DATA_XFR		0x00098
#define REG_MDP4_OVERLAY_FLUSH		0x18000

#define MDP4_INTR_OVERLAY0_DONE		0x00000001
#define MDP4_INTR_DMA_P_DONE		0x00000010
#define MDP4_FLUSH_MIXER0		0x00000001
#define MDP4_FLUSH_RGB1			0x00000010
#define MDP4_DISP_INTF_MDDI_PRIMARY	0x0000000a	/* primary + external MDDI */
#define MDP4_RD_REQ_3PENDING		0x00002222	/* MDP clk < AXI clk */
#define MDP4_PORTMAP_MODE_EBI2		0x00000003

/* DMA_P (primary display DMA, feeds MDDI) */
#define REG_MDP4_DMA_P_CONFIG		0x90000
#define REG_MDP4_DMA_P_SIZE		0x90004
#define REG_MDP4_DMA_P_IBUF_ADDR	0x90008
#define REG_MDP4_DMA_P_IBUF_Y_STRIDE	0x9000c
#define REG_MDP4_DMA_P_OUT_XY		0x90010
/* RGB565 out: G=6bit, B=5bit, R=5bit, +dither. BPC fields MUST be set --
 * dither-only (all BPC=0) emits zero bits per component => no pixels. */
#define MDP4_DMA_CONFIG_RGB565		((2 << 0) | (1 << 2) | (1 << 4) | (1u << 24))

/* overlay processor 0 (mixer 0, feeds DMA_P) */
#define REG_MDP4_OVLP0_BASE		0x10000
#define REG_MDP4_OVLP0_CFG		(REG_MDP4_OVLP0_BASE + 0x004)
#define REG_MDP4_OVLP0_SIZE		(REG_MDP4_OVLP0_BASE + 0x008)
#define REG_MDP4_OVLP0_BASE_ADDR	(REG_MDP4_OVLP0_BASE + 0x00c)
#define REG_MDP4_OVLP0_STRIDE		(REG_MDP4_OVLP0_BASE + 0x010)
#define REG_MDP4_LAYERMIXER_IN_CFG	0x10100
#define MDP4_OVLP_CFG_DIRECT_OUT	0x00000001	/* direct out to DMA_P */

/* RGB pipe 1 (source = our framebuffer) */
#define REG_MDP4_RGB1_BASE		0x40000
#define REG_MDP4_RGB1_SRC_SIZE		(REG_MDP4_RGB1_BASE + 0x000)
#define REG_MDP4_RGB1_SRC_XY		(REG_MDP4_RGB1_BASE + 0x004)
#define REG_MDP4_RGB1_DST_SIZE		(REG_MDP4_RGB1_BASE + 0x008)
#define REG_MDP4_RGB1_DST_XY		(REG_MDP4_RGB1_BASE + 0x00c)
#define REG_MDP4_RGB1_SRCP0_BASE	(REG_MDP4_RGB1_BASE + 0x010)
#define REG_MDP4_RGB1_SRC_YSTRIDE	(REG_MDP4_RGB1_BASE + 0x040)
#define REG_MDP4_RGB1_SRC_FORMAT	(REG_MDP4_RGB1_BASE + 0x050)
#define REG_MDP4_RGB1_SRC_UNPACK_PATTERN (REG_MDP4_RGB1_BASE + 0x054)
#define REG_MDP4_RGB1_OP_MODE		(REG_MDP4_RGB1_BASE + 0x058)
/* (unpack-1)<<13 | (bpp-1)<<9 | a<<6 | r<<4 | b<<2 | g; RGB565 => 0x4216 */
#define MDP4_RGB_SRC_FORMAT_RGB565	0x4216
/* The R/B order is in the unpack pattern, not the format word. The splash
 * (splash.h imageBuffer) is plain RGB565, so use the RGB565 source unpack
 * 0x00020001 (mainline DRM DRM_FORMAT_RGB565 mapping / downstream MDP_RGB_565).
 * The fbdev value 0x00010204 garbled the colours; BGR565 0x00010002 swapped
 * R/B (blue Tux feet). */
#define MDP4_RGB_UNPACK_RGB565		0x00020001

/* MDDI video packet descriptor */
#define MDDI_VDO_PACKET_PRIM		0xc3
#define MDDI_VDO_PACKET_DESC_RGB565	0x5565

/* layer mixer: RGB1 occupies bits [11:8]; stage 1 == base layer. */
#define LAYERMIXER_RGB1_SHIFT		8
#define LAYERMIXER_SLOT_MASK		0xf
#define LAYERMIXER_STAGE_BASE		1

#define MDP4_WH(w, h)	((((h) & 0xffff) << 16) | ((w) & 0xffff))
#define MDP4_XY(x, y)	((((y) & 0xffff) << 16) | ((x) & 0xffff))

static struct fbcon_config mdp4_fb;
static int mdp4_pipe_configured;

/*
 * MDP4 top-level bring-up. Mirrors the mainline mdp4_hw_init: EBI2 portmap,
 * MDDI as the primary display interface, 3 outstanding read requests, and the
 * per-frame DONE interrupts latched into STATUS (we poll STATUS, no ISR).
 * Clocks + MDDI link are already up from HBOOT.
 */
static void mdp4_mddi_hw_init(void)
{
	dprintf(INFO, "mdp4-mddi: MDP HW_VERSION=0x%08x\n",
		mdp4_rd(REG_MDP4_VERSION));

	mdp4_wr(REG_MDP4_PORTMAP_MODE,  MDP4_PORTMAP_MODE_EBI2);
	mdp4_wr(REG_MDP4_DISP_INTF_SEL, MDP4_DISP_INTF_MDDI_PRIMARY);
	mdp4_wr(REG_MDP4_RD_REQ,        MDP4_RD_REQ_3PENDING);
	mdp4_wr(REG_MDP4_INTR_CLEAR,    MDP4_INTR_OVERLAY0_DONE | MDP4_INTR_DMA_P_DONE);
	mdp4_wr(REG_MDP4_INTR_ENABLE,   MDP4_INTR_OVERLAY0_DONE | MDP4_INTR_DMA_P_DONE);
}

/* Program the RGB1 -> OVLP0 -> DMA_P -> MDDI chain for the framebuffer. */
static void mdp4_mddi_update(struct fbcon_config *fb)
{
	unsigned fb_phys = (unsigned)PA((addr_t)fb->base);
	unsigned stride  = fb->stride * (fb->bpp / 8);	/* byte stride */
	unsigned wh      = MDP4_WH(fb->width, fb->height);
	unsigned reg;

	/* One-time: seed the MDDI video-packet descriptor (RGB565, primary). */
	if (!mdp4_pipe_configured) {
		mdp4_wr(REG_MDP4_MDDI_PARAM_WR_SEL, 0);
		mdp4_wr(REG_MDP4_MDDI_PARAM,
			(MDDI_VDO_PACKET_DESC_RGB565 << 16) | MDDI_VDO_PACKET_PRIM);
		mdp4_wr(REG_MDP4_MDDI_DATA_XFR, 0x01);
		mdp4_pipe_configured = 1;
	}

	/* RGB pipe 1 from our framebuffer */
	mdp4_wr(REG_MDP4_RGB1_SRC_SIZE,           wh);
	mdp4_wr(REG_MDP4_RGB1_SRC_XY,             0);
	mdp4_wr(REG_MDP4_RGB1_DST_SIZE,           wh);
	mdp4_wr(REG_MDP4_RGB1_DST_XY,             0);
	mdp4_wr(REG_MDP4_RGB1_SRCP0_BASE,         fb_phys);
	mdp4_wr(REG_MDP4_RGB1_SRC_YSTRIDE,        stride);
	mdp4_wr(REG_MDP4_RGB1_SRC_FORMAT,         MDP4_RGB_SRC_FORMAT_RGB565);
	mdp4_wr(REG_MDP4_RGB1_SRC_UNPACK_PATTERN, MDP4_RGB_UNPACK_RGB565);
	mdp4_wr(REG_MDP4_RGB1_OP_MODE,            0);

	/* RGB1 -> base stage of mixer 0 */
	reg  = mdp4_rd(REG_MDP4_LAYERMIXER_IN_CFG);
	reg &= ~(LAYERMIXER_SLOT_MASK << LAYERMIXER_RGB1_SHIFT);
	reg |=  (LAYERMIXER_STAGE_BASE << LAYERMIXER_RGB1_SHIFT);
	mdp4_wr(REG_MDP4_LAYERMIXER_IN_CFG, reg);

	/* overlay proc 0 -> direct out to DMA_P */
	mdp4_wr(REG_MDP4_OVLP0_CFG,       MDP4_OVLP_CFG_DIRECT_OUT);
	mdp4_wr(REG_MDP4_OVLP0_SIZE,      wh);
	mdp4_wr(REG_MDP4_OVLP0_BASE_ADDR, fb_phys);
	mdp4_wr(REG_MDP4_OVLP0_STRIDE,    stride);

	/* DMA_P -> MDDI */
	mdp4_wr(REG_MDP4_DMA_P_SIZE,          wh);
	mdp4_wr(REG_MDP4_DMA_P_IBUF_ADDR,     fb_phys);
	mdp4_wr(REG_MDP4_DMA_P_IBUF_Y_STRIDE, stride);
	mdp4_wr(REG_MDP4_DMA_P_OUT_XY,        0);
	mdp4_wr(REG_MDP4_DMA_P_CONFIG,        MDP4_DMA_CONFIG_RGB565);
}

/*
 * Commit one frame. Flush the mixer0 + RGB1 shadow registers, kick the overlay
 * processor (write 0 to OVLP0_KICK), then wait for OVERLAY0+DMA_P DONE and
 * clear it (STATUS latches regardless of ENABLE; unacked DONE stalls the engine
 * after a few frames). Bounded so a missing DONE cannot hang the boot.
 */
void mdp4_mddi_kickoff(void)
{
	unsigned done = MDP4_INTR_OVERLAY0_DONE | MDP4_INTR_DMA_P_DONE;
	int t;

	/*
	 * Push pending CPU writes to DRAM before the MDDI DMA reads the
	 * framebuffer. fbcon draws with the cache on and fbcon_flush() cleans
	 * the cache only *after* calling update_start() (us), so small writes
	 * like the menu's glyphs would still be in the cache when we kick and
	 * the DMA would scan out stale memory (a full-screen splash self-evicts
	 * and happened to work; the menu's last-drawn options did not).
	 */
	arch_clean_invalidate_cache_range((addr_t)mdp4_fb.base,
		mdp4_fb.width * mdp4_fb.height * (mdp4_fb.bpp / 8));

	mdp4_wr(REG_MDP4_INTR_CLEAR, done);
	mdp4_wr(REG_MDP4_OVERLAY_FLUSH, MDP4_FLUSH_MIXER0 | MDP4_FLUSH_RGB1);
	mdp4_wr(REG_MDP4_OVLP0_KICK, 0);

	for (t = 0; t < 5000; t++) {
		if (mdp4_rd(REG_MDP4_INTR_STATUS) & done)
			break;
		udelay(20);
	}
	mdp4_wr(REG_MDP4_INTR_CLEAR, done);
}

/* fbcon update_start hook: re-program + push the registered framebuffer. */
static void mdp4_mddi_flush(void)
{
	mdp4_mddi_update(&mdp4_fb);
	mdp4_mddi_kickoff();
}

/*
 * Bring up the MDP4->MDDI scanout and return an fbcon_config for the console.
 * Mirrors mddi_init()/lcdc_init(): allocate the framebuffer, init the hardware,
 * and hand back a config whose update_start() pushes a frame.
 */
struct fbcon_config *mdp4_mddi_init(void)
{
	unsigned w = TARGET_XRES, h = TARGET_YRES;
	unsigned size = w * h * 2;	/* RGB565 */
	void *base = (void *)LCDC_FB_ADDR;

	memset(base, 0, size);

	mdp4_fb.base         = base;
	mdp4_fb.width        = w;
	mdp4_fb.height       = h;
	mdp4_fb.stride       = w;
	mdp4_fb.bpp          = 16;
	mdp4_fb.format       = FB_FORMAT_RGB565;
	mdp4_fb.update_start = mdp4_mddi_flush;
	mdp4_fb.update_done  = NULL;

	mdp4_pipe_configured = 0;
	mdp4_mddi_hw_init();

	/*
	 * Program the RGB1 -> OVLP0 -> DMA_P scanout pipe once, here in the setup.
	 * cont-splash owns the per-frame refresh via mdp4_mddi_kickoff()
	 * (fb->update_start, which mdp_setup_refresh() overrides to a kickoff-only
	 * path once it detects command mode). That kickoff only flushes + kicks the
	 * already-configured pipe; it does NOT re-point it at the framebuffer, so
	 * the pipe must be set up now or nothing is ever scanned out.
	 */
	mdp4_mddi_update(&mdp4_fb);

	dprintf(INFO, "mdp4-mddi: %ux%u RGB565 fb @ %p (phys 0x%08x)\n",
		w, h, base, (unsigned)PA((addr_t)base));
	return &mdp4_fb;
}
