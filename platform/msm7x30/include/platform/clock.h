/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * msm7x30 clock prototypes.
 *
 * These functions are defined in platform/msm7x30/acpuclock.c and
 * platform/msm_shared/proc_comm.c but historically had no header (the tree
 * relied on implicit declarations, which modern toolchains reject). Declare
 * them here; <platform/clock.h> is the conventional location other platforms
 * use and is included by platform/msm_shared/{mmc,crypto_eng}.c.
 */
#ifndef __PLATFORM_MSM7X30_CLOCK_H
#define __PLATFORM_MSM7X30_CLOCK_H

#include <stdint.h>

/* acpuclock.c */
void acpu_clock_init(void);
void hsusb_clock_init(void);
void adm_enable_clock(void);
void ce_clock_init(void);
void spm_init(void);
void mddi_pmdh_clock_init(void);
void mdp_lcdc_clock_init(void);
void clock_init_mmc(uint32_t interface);
void clock_config_mmc(uint32_t interface, uint32_t freq);

/* proc_comm.c */
void usb_clock_init(void);
void mdp_clock_init(unsigned rate);
void mdp_clock_disable(void);
void lcdc_clock_init(unsigned rate);
void lcdc_clock_disable(void);
void mddi_clock_init(unsigned num, unsigned rate);
void uart1_clock_init(void);
void uart2_clock_init(void);
void uart3_clock_init(void);
int mmc_clock_enable_disable(unsigned id, unsigned enable);
int mmc_clock_set_rate(unsigned id, unsigned rate);
int mmc_clock_get_rate(unsigned id);

#endif
