// SPDX-License-Identifier: BSD-3-Clause
/* Copyright (c) 2023 Nikita Travkin <nikita@trvn.ru> */

#include <debug.h>
#include <lib/bio.h>
#include <lib/fs.h>
#include <list.h>
#include <stdlib.h>
#include <target.h>

#include <lk2nd/boot.h>
#include <lk2nd/hw/bdev.h>

#include "boot.h"

#ifndef LK2ND_BOOT_MIN_SIZE
#define LK2ND_BOOT_MIN_SIZE (16 * 1024 * 1024)
#endif

/**
 * lk2nd_scan_fs() - Mount each candidate filesystem and run @fn on it.
 * @fn:  called with the mountpoint of each successfully mounted fs; return
 *       true to stop scanning (or boot and never return).
 * @ctx: passed through to @fn.
 */
static void lk2nd_scan_fs(bool (*fn)(const char *root, void *ctx), void *ctx)
{
	struct bdev_struct *bdevs = bio_get_bdevs();
	char mountpoint[16];
	bdev_t *bdev;
	int ret;

	list_for_every_entry(&bdevs->list, bdev, bdev_t, node) {

		/* Skip top level block devices. */
		if (!bdev->is_leaf)
			continue;

		/*
		 * Skip the Android "system" partition(s). They hold the full OS
		 * image (hundreds of MB) and never carry an extlinux config, but
		 * mounting one and walking its entire directory tree during the
		 * scan costs ~2.5 s and tens of KB of debug log on the Speedy.
		 * Prefix match also covers slotted variants (system_a/system_b).
		 */
		if (bdev->label && !strncmp(bdev->label, "system", strlen("system")))
			continue;

		/*
		 * Skip partitions that are too small to have a boot fs on.
		 *
		 * 'boot' partition is explicitly allowed to have a small fs on it
		 * in case one installs next stage bootloader package (i.e. u-boot)
		 * there but still wants to make use of lk2nd's device database.
		 */
		if (bdev->size < LK2ND_BOOT_MIN_SIZE &&
		    !(bdev->label && !strncmp(bdev->label, "boot", strlen("boot"))))
			continue;

		snprintf(mountpoint, sizeof(mountpoint), "/%s", bdev->name);
		ret = fs_mount(mountpoint, "ext2", bdev->name);
		dprintf(INFO, "boot: scan %s [%s]: ext2 mount %s\n", bdev->name,
			bdev->label ? bdev->label : "-", ret < 0 ? "FAILED" : "OK");
		if (ret < 0)
			continue;

		if (fn(mountpoint, ctx))
			return;
	}
}

static bool scan_autorun(const char *root, void *ctx)
{
	/* bring-up: print the tree at INFO (lk2nd_print_file_tree already uses
	 * INFO) so we see each mounted partition's contents without global SPEW,
	 * which floods the log with per-command MMC traffic. */
	lk2nd_print_file_tree((char *)root, " ");

	lk2nd_extlinux_autorun(root);
	dprintf(INFO, "boot: %s mounted but no bootable /extlinux/extlinux.conf\n", root);
	return false;	/* keep scanning the remaining filesystems */
}

/**
 * lk2nd_scan_devices() - Scan filesystems and try to boot
 */
static void lk2nd_scan_devices(void)
{
	dprintf(INFO, "boot: Trying to boot from the file system...\n");
	lk2nd_scan_fs(scan_autorun, NULL);
	dprintf(INFO, "boot: Bootable file system not found. Reverting to android boot.\n");
}

static bool scan_probe(const char *root, void *ctx)
{
	struct extlinux_conf **out = ctx;

	*out = lk2nd_extlinux_probe(root);
	return *out != NULL;	/* stop at the first config found */
}

/**
 * lk2nd_extlinux_scan() - Find and probe the first extlinux.conf.
 *
 * Used by the boot menu, which runs on the fastboot path and so does not go
 * through lk2nd_boot(). Returns a probed conf (free with
 * lk2nd_extlinux_free()) or NULL if no config was found.
 */
struct extlinux_conf *lk2nd_extlinux_scan(void)
{
	struct extlinux_conf *conf = NULL;

	lk2nd_bdev_init();	/* idempotent; the menu path skips lk2nd_boot() */
	lk2nd_scan_fs(scan_probe, &conf);
	return conf;
}

/**
 * lk2nd_boot() - Try to boot the OS.
 *
 * This method is supposed to be called from aboot.
 * If appropriate OS is found, it will be booted, and this
 * method will never return.
 */
void lk2nd_boot(void)
{
	static bool init_done = false;

	if (!init_done) {
		lk2nd_bdev_init();
		init_done = true;
	}

	lk2nd_scan_devices();
}
