/*
 * Copyright (c) 2009, Google Inc.
 * All rights reserved.
 * Copyright (c) 2009-2011, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *  * Neither the name of Google, Inc. nor the names of its contributors
 *    may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <debug.h>
#include <dev/keys.h>
#include <dev/gpio.h>
#include <dev/ssbi.h>
#include <lib/ptable.h>
#include <dev/flash.h>
#include <smem.h>
#include <reg.h>
#include <mmc.h>
#include <platform/iomap.h>
#include <platform/gpio.h>	/* GPIO_CFG() + gpio_tlmm_config() (-> gpio_hw.h) */
#include <platform/machtype.h>
#if TARGET_USES_RSPIN_LOCK
#include <platform/remote_spinlock.h>
#endif
#include <platform.h>
#include <target.h>
#include <crypto_hash.h>
#include <string.h>

/* defined in platform/msm_shared/smem_ptable.c */
extern void smem_add_modem_partitions(struct ptable *flash_ptable);

/* msm7x30 PMIC rails are modem-owned; reached via proc_comm (no header).
 * Defined in platform/msm_shared/proc_comm.c -> PCOM_VREG_SWITCH/SET_LEVEL. */
extern int vreg_enable(unsigned id);
extern int vreg_set_level(unsigned id, unsigned mv);

#if DEVICE_TREE
/*
 * Fill the kernel's /memory node for update_device_tree(). The HTC Speedy dtb
 * (qcom-msm7630-htc-speedy.dts) already carries the curated two-bank reg
 * (memory@4000000: 0x04000000+0x0C000000 and 0x20000000+0x0BA00000) that
 * fastboot-boot proves correct, and the generic SMEM-walking version would
 * additionally hand Linux modem-reserved DDR partitions. So keep the dtb's reg
 * verbatim: returning without calling dev_tree_add_mem_info() leaves the
 * existing reg in place (the first add would otherwise *replace* it), while
 * update_device_tree() still folds in cmdline + initrd.
 */
uint32_t target_dev_tree_mem(void *fdt, uint32_t memory_node_offset)
{
	(void)fdt;
	(void)memory_node_offset;
	return 0;
}
#endif

/*
 * Volume keys -- the standard target_volume_up()/down() hooks (override the
 * __WEAK stubs in target/init.c) that lk2nd_keys_pressed(), the boot menu, and
 * mdtp all route through. The HTC Speedy's vol rocker is on PM8058 GPIO 27 (up)
 * / 29 (down). The PM8058 GPIO *level* is not in the GPIO config block
 * (0x150+n); mainline pm8xxx_gpio_get() reads it from the PMIC IRQ real-time
 * status. GPIO N -> PMIC IRQ (N-1)+0xC0, so GPIO 27 = IRQ 218 (block 27, bit 2)
 * and GPIO 29 = IRQ 220 (block 27, bit 4). Pads are active-low (pull-up), so
 * pressed == the RT-status bit is clear. i2c_ssbi_*_bytes drive SSBI6 + the
 * 9-bit (0x1Cx) register address via MODE2.
 */
#define PM8058_IRQ_BLK_SEL	0x1C0	/* SSBI_REG_ADDR_IRQ_BASE(0x1BB) + 5 */
#define PM8058_IRQ_RT_STATUS	0x1C3	/* + 8: real-time line levels */

static unsigned char pm8058_irq_rt_status(unsigned char block)
{
	unsigned char rt = 0xff;	/* default "released" if the read fails */

	i2c_ssbi_write_bytes(&block, 1, PM8058_IRQ_BLK_SEL);
	i2c_ssbi_read_bytes(&rt, 1, PM8058_IRQ_RT_STATUS);
	return rt;
}

int target_volume_up(void)		/* PM8058 GPIO 27, active-low */
{
	return !((pm8058_irq_rt_status(27) >> 2) & 1);
}

uint32_t target_volume_down(void)	/* PM8058 GPIO 29, active-low */
{
	return !((pm8058_irq_rt_status(27) >> 4) & 1);
}

/*
 * USB Mass Storage ('oem ums'): this device's MBR labels the cache partition
 * "persist", so default to it and map the user-facing "cache" onto it.
 */
const char *target_ums_default_lun(void)
{
	return "persist";
}

const char *target_ums_filter(const char *name)
{
	if (!strcmp(name, "cache"))
		return "persist";
	return name;
}

/*
 * The cache ("persist") partition is always safe to expose read-write. With
 * LK2ND_UMS_ALLOW_PROT_ANDROID_RW the protected Android partitions (system,
 * userdata) are writable too -- handy for editing a rootfs over USB, but easy
 * to corrupt a live install with, so it is opt-in.
 */
bool target_ums_allow_rw(const char *partname)
{
	if (!strcmp(partname, "persist"))
		return true;
#if LK2ND_UMS_ALLOW_PROT_ANDROID_RW
	if (!strcmp(partname, "system") || !strcmp(partname, "userdata"))
		return true;
#endif
	return false;
}

/* ---- USB / ULPI bring-up (msm7x30 integrated HS-USB PHY) ------------------
 *
 * udc_init() (platform/msm_shared/hsusb.c) resets the USB *controller* and
 * selects the ULPI PHY (PORTSC PTS) before calling this hook. For bring-up we
 * deliberately skip the PHY *reset*: HBOOT already powered, clocked and
 * un-reset the PHY for its own USB fastboot, so the still-running PHY is
 * reachable over ULPI as-is. All we do here is prove the ULPI viewport link is
 * alive -- read the PHY vendor/product IDs and round-trip the scratch register.
 *
 * Bounded polling (the shared ulpi_read/ulpi_write spin on RUN forever) so a
 * dead link is reported to the (ramoops) log rather than hanging lk2nd; there
 * is no UART on this target.
 */
#define USB_ULPI_VIEWPORT	(MSM_USB_BASE + 0x0170)
#define ULPI_VP_RUN		(1 << 30)
#define ULPI_VP_WRITE		(1 << 29)
#define ULPI_VP_ADDR(n)		(((n) & 0xff) << 16)
#define ULPI_VP_DATA(n)		((n) & 0xff)
#define ULPI_VP_DATA_READ(v)	(((v) >> 8) & 0xff)

static int htcspeedy_ulpi_sync(void)
{
	unsigned timeout = 100000;	/* RUN self-clears well under 1us when live */

	while ((readl(USB_ULPI_VIEWPORT) & ULPI_VP_RUN) && --timeout)
		;
	return timeout ? 0 : -1;
}

static int htcspeedy_ulpi_read(unsigned char reg, unsigned char *val)
{
	writel(ULPI_VP_RUN | ULPI_VP_ADDR(reg), USB_ULPI_VIEWPORT);
	if (htcspeedy_ulpi_sync())
		return -1;
	*val = ULPI_VP_DATA_READ(readl(USB_ULPI_VIEWPORT));
	return 0;
}

static int htcspeedy_ulpi_write(unsigned char reg, unsigned char val)
{
	writel(ULPI_VP_RUN | ULPI_VP_WRITE | ULPI_VP_ADDR(reg) | ULPI_VP_DATA(val),
	       USB_ULPI_VIEWPORT);
	return htcspeedy_ulpi_sync();
}

void target_usb_init(void)
{
	unsigned char vid_lo = 0, vid_hi = 0, pid_lo = 0, pid_hi = 0;
	unsigned char debug = 0, scratch = 0;
	int rc;

	/* PHY vendor/product ID (ULPI regs 0x00..0x03) + Debug/linestate (0x15). */
	rc  = htcspeedy_ulpi_read(0x00, &vid_lo);
	rc |= htcspeedy_ulpi_read(0x01, &vid_hi);
	rc |= htcspeedy_ulpi_read(0x02, &pid_lo);
	rc |= htcspeedy_ulpi_read(0x03, &pid_hi);
	if (rc) {
		dprintf(CRITICAL, "usb: ULPI link DEAD (viewport RUN stuck)\n");
		return;
	}
	htcspeedy_ulpi_read(0x15, &debug);
	dprintf(INFO, "usb: ULPI PHY vid=%02x%02x pid=%02x%02x debug=0x%02x\n",
		vid_hi, vid_lo, pid_hi, pid_lo, debug);

	/* Scratch register (0x16) round-trip proves R/W over the link. */
	htcspeedy_ulpi_write(0x16, 0xa5);
	htcspeedy_ulpi_read(0x16, &scratch);
	dprintf(INFO, "usb: ULPI scratch wrote 0xa5 read 0x%02x (%s)\n",
		scratch, scratch == 0xa5 ? "OK" : "MISMATCH");
}

/* persistent (ramoops) console; no-op stub in platform/msm_shared/debug.c */
void lk2nd_console_init(void);

#define MSM8255_ID                 74
#define MSM8655_ID                 75
#define APQ8055_ID                 85

#define VARIABLE_LENGTH        0x10101010
#define DIFF_START_ADDR        0xF0F0F0F0
#define NUM_PAGES_PER_BLOCK    0x40

static unsigned mmc_sdc_base[] =
    { MSM_SDC1_BASE, MSM_SDC2_BASE, MSM_SDC3_BASE, MSM_SDC4_BASE };

static struct ptable flash_ptable;
static int hw_platform_type = -1;

/* Setting this variable to different values defines the
 * behavior of CE engine:
 * platform_ce_type = CRYPTO_ENGINE_TYPE_NONE : No CE engine
 * platform_ce_type = CRYPTO_ENGINE_TYPE_SW : Software CE engine
 * platform_ce_type = CRYPTO_ENGINE_TYPE_HW : Hardware CE engine
 * Behavior is determined in the target code.
 */
static crypto_engine_type platform_ce_type = CRYPTO_ENGINE_TYPE_HW;

/* for these partitions, start will be offset by either what we get from
 * smem, or from the above offset if smem is not useful. Also, we should
 * probably have smem_ptable code populate our flash_ptable.
 *
 * When smem provides us with a full partition table, we can get rid of
 * this altogether.
 *
 */
static struct ptentry board_part_list[] = {
	{
	 .start = 0,
	 .length = 10 /* In MB */ ,
	 .name = "boot",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 256 /* In MB */ ,
	 .name = "system",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 5 /* In MB */ ,
	 .name = "cache",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 1 /* In MB */ ,
	 .name = "misc",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 1 /* In MB */ ,
	 .name = "devinfo",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = VARIABLE_LENGTH,
	 .name = "userdata",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 3 /* In MB */ ,
	 .name = "persist",
	 },
	{
	 .start = DIFF_START_ADDR,
	 .length = 10 /* In MB */ ,
	 .name = "recovery",
	 },
};

static int num_parts = sizeof(board_part_list) / sizeof(struct ptentry);

void smem_ptable_init(void);
unsigned smem_get_apps_flash_start(void);
unsigned smem_read_alloc_entry_offset(smem_mem_type_t, void *, int, int);

void keypad_init(void);

static int emmc_boot = -1;	/* set to uninitialized */
int target_is_emmc_boot(void);
static int platform_version = -1;
static int target_msm_id = -1;
static int interleaved_mode_enabled = -1;
void enable_interleave_mode(int);

int target_is_interleaved_mode(void)
{
	struct smem_board_info_v4 board_info_v4;
	unsigned int board_info_len = 0;
	unsigned smem_status;
	char *build_type;
	unsigned format = 0;

	if (interleaved_mode_enabled != -1) {
		return interleaved_mode_enabled;
	}

	smem_status = smem_read_alloc_entry_offset(SMEM_BOARD_INFO_LOCATION,
						   &format, sizeof(format), 0);
	if (!smem_status) {
		if ((format == 3) || (format == 4)) {
			if (format == 4)
				board_info_len = sizeof(board_info_v4);
			else
				board_info_len =
				    sizeof(board_info_v4.board_info_v3);

			smem_status =
			    smem_read_alloc_entry(SMEM_BOARD_INFO_LOCATION,
						  &board_info_v4,
						  board_info_len);
			if (!smem_status) {
				build_type =
				    (char *)(board_info_v4.
					     board_info_v3.build_id) + 9;

				interleaved_mode_enabled = 0;

				if (*build_type == 'C') {
					interleaved_mode_enabled = 1;
				}
			}
		}
	}

	return interleaved_mode_enabled;
}

void target_mmc_caps(struct mmc_host *host)
{
	/* HTC Speedy: internal MoviNAND eMMC on SDC2 is wired 4-bit (per Linux
	 * qcom-msm7630-htc-speedy.dts: sdcc2 bus-width = 4). 8-bit is sdcc1/WiMAX,
	 * which is disabled. The external microSD on SDC4 negotiates its own width. */
	host->caps.ddr_mode = 0;
	host->caps.hs200_mode = 0;
	host->caps.bus_width = MMC_BOOT_BUS_WIDTH_4_BIT;
	host->caps.hs_clk_rate = MMC_CLK_50MHZ;
}

/*
 * Mux the SDCC2 (eMMC) pads. lk has been riding on whatever HBOOT left the pins
 * in; that holds for CMD/CLK (CID/CSD work) but not for the DAT lines through a
 * controller reset -- so the first DAT0 operation (the CMD6 HS_TIMING switch,
 * which busy-waits on MCI PROG_DONE = DAT0 going high) spins forever. Program
 * the full 4-bit bus the way Linux does in qcom-msm7630-htc-speedy.dts
 * (sdc2_pins): GPIO 64=CLK 65=CMD 66=DAT3 67=DAT2 68=DAT1 69=DAT0, func 1, no
 * pull (board has external pull-ups), 8 mA. Routed via proc_comm (the modem
 * owns the TLMM), so call this AFTER modem-up.
 */
static void htcspeedy_sdc2_gpio_config(void)
{
	static const unsigned sdc2_pins[] = {
		GPIO_CFG(64, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* CLK  */
		GPIO_CFG(65, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* CMD  */
		GPIO_CFG(66, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* DAT3 */
		GPIO_CFG(67, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* DAT2 */
		GPIO_CFG(68, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* DAT1 */
		GPIO_CFG(69, 1, GPIO_OUTPUT, GPIO_NO_PULL, GPIO_8MA), /* DAT0 */
	};
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(sdc2_pins); i++)
		gpio_tlmm_config(sdc2_pins[i], GPIO_ENABLE);
}

void target_init(void)
{
	unsigned offset;
	struct flash_info *flash_info;
	unsigned total_num_of_blocks;
	unsigned next_ptr_start_adr = 0;
	unsigned blocks_per_1MB = 8;	/* Default value of 2k page size on 256MB flash drive */
	unsigned base_addr;
	unsigned char slot;
	int i;

	dprintf(INFO, "target_init()\n");

	/* Bring up the persistent (ramoops) console now that the MMU is up, so
	 * the boot log survives a warm reboot and can be read from Linux. */
	lk2nd_console_init();

#if TARGET_USES_RSPIN_LOCK
	if(remote_spinlock_init(&rlock))
		dprintf(SPEW,"Failed to Initialize remote spin locks\n");
#endif

#if (!ENABLE_NANDWRITE) && (!WITH_LK2ND_DEVICE)
	keys_init();
	keypad_init();
#endif

	/* Display splash screen if enabled */
#if DISPLAY_SPLASH_SCREEN
	display_init();
	dprintf(SPEW, "Diplay initialized\n");
	display_image_on_screen();
#endif

	if (target_is_emmc_boot()) {
		/* Must wait for modem-up before we can intialize MMC.
		 */
		while (readl(MSM_SHARED_BASE + 0x14) != 1) ;

		/* Bring up the PMIC rails Linux tags regulator-always-on (dtb:
		 * gp10 id 35, wlan-1v8 id 15, vmmc-ip id 18) using the same
		 * PCOM_VREG_SWITCH RPC the mainline pcom-vreg driver makes. gp10 is
		 * the general-purpose LDO (LED/SD). Harmless -- these are always-on
		 * under Linux anyway. */
		vreg_enable(35);		/* gp10: general-purpose LDO (LED/SD) */
		vreg_enable(15);		/* wlan-1v8 */
		vreg_enable(18);		/* vmmc-ip (modem-owned) */

		/* Mux the SDCC2 eMMC pads (esp. DAT0-3) before touching the
		 * controller -- needs the modem up (proc_comm TLMM RPC). */
		htcspeedy_sdc2_gpio_config();

		/* Internal eMMC is on SDCC2 (slot 2, 0xA0500000), 4-bit, PIO --
		 * matches Linux qcom-msm7630-htc-speedy.dts. */
		slot = 2;
		base_addr = mmc_sdc_base[slot - 1];
		if (mmc_boot_main(slot, base_addr)) {
			/* Trying Slot 4 next */
			slot = 4;
			base_addr = mmc_sdc_base[slot - 1];
			if (mmc_boot_main(slot, base_addr)) {
				dprintf(CRITICAL, "mmc init failed!");
				ASSERT(0);
			}
		}
		return;
	}

	ptable_init(&flash_ptable);
	smem_ptable_init();

	flash_init();
	flash_info = flash_get_info();
	ASSERT(flash_info);
	enable_interleave_mode(target_is_interleaved_mode());

	offset = smem_get_apps_flash_start();
	if (offset == 0xffffffff)
		while (1) ;

	total_num_of_blocks = flash_info->num_blocks;
	blocks_per_1MB = (1 << 20) / (flash_info->block_size);

	for (i = 0; i < num_parts; i++) {
		struct ptentry *ptn = &board_part_list[i];
		unsigned len = ((ptn->length) * blocks_per_1MB);

		if (ptn->start != 0)
			ASSERT(ptn->start == DIFF_START_ADDR);

		ptn->start = next_ptr_start_adr;

		if (ptn->length == VARIABLE_LENGTH) {
			unsigned length_for_prt = 0;
			unsigned j;
			for (j = i + 1; j < num_parts; j++) {
				struct ptentry *temp_ptn = &board_part_list[j];
				ASSERT(temp_ptn->length != VARIABLE_LENGTH);
				length_for_prt +=
				    ((temp_ptn->length) * blocks_per_1MB);
			}
			len =
			    total_num_of_blocks - (offset + ptn->start +
						   length_for_prt);
			ASSERT(len >= 0);
		}
		next_ptr_start_adr = ptn->start + len;
		if (target_is_interleaved_mode()) {
			ptable_add(&flash_ptable, ptn->name,
				   offset + (ptn->start / 2), (len / 2),
				   ptn->flags, TYPE_APPS_PARTITION,
				   PERM_WRITEABLE);
		} else {
			ptable_add(&flash_ptable, ptn->name,
				   offset + ptn->start, len, ptn->flags,
				   TYPE_APPS_PARTITION, PERM_WRITEABLE);
		}
	}

	smem_add_modem_partitions(&flash_ptable);

	ptable_dump(&flash_ptable);
	flash_set_ptable(&flash_ptable);
}

int target_platform_version(void)
{
	return platform_version;
}

int target_is_msm8x55(void)
{
	if ((target_msm_id == MSM8255_ID) ||
	    (target_msm_id == MSM8655_ID) || (target_msm_id == APQ8055_ID))
		return 1;
	else
		return 0;
}

unsigned board_machtype(void)
{
	/*
	 * HTC Speedy is a fixed device, so return its machine type directly
	 * rather than probing SMEM board-info (which only distinguishes the
	 * MSM7x30/8x55 SURF/FFA/FLUID reference boards).
	 */
	hw_platform_type = LINUX_MACHTYPE_SPEEDY;
	return hw_platform_type;
}

void reboot_device(unsigned reboot_reason)
{
	reboot(reboot_reason);
}

/*
 * lk2nd's on-screen boot menu (lk2nd/device/menu) references two symbols that
 * normally come from platform/msm_shared/{scm,reboot}.o, neither of which is
 * built for this msm7x30 target. Provide them here:
 *
 *  - is_scm_armv8_support(): the Scorpion CPU is ARMv7, so the SCM interface is
 *    the legacy 32-bit one -- never armv8.
 *  - shutdown_device(): power off through the modem via power_off() (proc_comm
 *    PCOM_POWER_DOWN), the same RPC layer reboot() uses. reboot.c's version
 *    drives MPM2/PS_HOLD registers that do not exist on msm7x30.
 */
bool is_scm_armv8_support(void)
{
	return false;
}

void shutdown_device(void)
{
	power_off();
}

unsigned check_reboot_mode(void)
{
	unsigned mode[2] = { 0, 0 };
	unsigned int mode_len = sizeof(mode);
	unsigned smem_status;

	smem_status = smem_read_alloc_entry(SMEM_APPS_BOOT_MODE,
					    &mode, mode_len);
	if (smem_status) {
		dprintf(CRITICAL,
			"ERROR: unable to read shared memory for reboot mode\n");
		return 0;
	}
	return mode[0];
}

static unsigned target_check_power_on_reason(void)
{
	unsigned power_on_status = 0;
	unsigned int status_len = sizeof(power_on_status);
	unsigned smem_status;

	smem_status = smem_read_alloc_entry(SMEM_POWER_ON_STATUS_INFO,
					    &power_on_status, status_len);

	if (smem_status) {
		dprintf(CRITICAL,
			"ERROR: unable to read shared memory for power on reason\n");
	}

	return power_on_status;
}

#if _EMMC_BOOT
void target_serialno(unsigned char *buf)
{
	unsigned int serialno;
	serialno = mmc_get_psn();
	snprintf(buf, 13, "%x", serialno);
}

int emmc_recovery_init(void)
{
	int rc;
	rc = _emmc_recovery_init();
	return rc;
}
#endif

crypto_engine_type board_ce_type(void)
{
	return platform_ce_type;
}

int machine_is_ffa(void)
{
	unsigned mach_type;
	int ret = 0;

	mach_type = board_machtype();
	switch(mach_type) {
	case LINUX_MACHTYPE_8x55_FFA:
	case LINUX_MACHTYPE_7x30_FFA:
		ret = 1;
		break;
	default:
		ret = 0;
	}
	return ret;
}
