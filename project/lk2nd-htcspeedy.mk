# SPDX-License-Identifier: BSD-3-Clause
TARGET := htcspeedy

# HTC Speedy boots from eMMC.
EMMC_BOOT := 1

# Stage the whole kernel boot (zImage + dtb + initrd) inside RAM bank 1
# (0x04000000-0x10000000, 192 MiB; DT memory@4000000, /proc/iomem "System RAM
# 04000000-0fffffff"). DDR_START (iomap.h) is the base; this caps the window so
# choose_addrs places the ramdisk near 0x10000000, well above the kernel at
# 0x04008000, and never spills into the non-RAM hole at 0x10000000-0x20000000
# (bank 2 at 0x20000000 is non-contiguous). The 50 MiB default slid the ramdisk
# down onto the kernel with a large initramfs.
LK2ND_BOOT_MEM_SIZE := 0x0C000000

# This kernel is device-tree-only (DT / CONFIG_ARM_APPENDED_DTB). boot_linux must
# update_device_tree() the loaded dtb (fold in cmdline + initrd) and hand r2=dtb.
# Without DEVICE_TREE it falls back to generate_atags(), which writes an ATAG_CORE
# header over the dtb at the tags pointer (dtb-magic reads 0x00000002) and the DT
# kernel dies before its console.
DEFINES += DEVICE_TREE=1

# Display (MDP4 + MDDI): reuse HBOOT's live panel + the MDP4 scanout
# (mdp4_mddi.c, MDP4_MDDI). M1 bring-up.
ENABLE_DISPLAY := 1

# Mirror the boot log into a Linux-readable ramoops/pstore "console" region that
# survives a warm reboot (set your Linux ramoops "reg" to match, with
# ecc-size=0). Adjust BASE/SIZE to a reserved region on your device.
DEFINES += LK2ND_RAMOOPS_CONSOLE_BASE=0x2FC00000
DEFINES += LK2ND_RAMOOPS_CONSOLE_SIZE=0x40000
# Enter lk2nd's own USB fastboot when Volume-Up is held at boot (read via the
# target_volume_up() PM8058 hook, since check_reboot_mode()/keypad are
# unreliable here). Without it, boot always takes the extlinux path.
DEFINES += ENABLE_FASTBOOT_KEY=1

# get_ddr_start()/smem_get_ddr_size() are unusable on this msm7x30. Its SMEM RAM
# table tags entries with type != SYS_MEMORY, so is_ddr() matches none and both
# return 0, and check_ddr_addr_range_bound() would then reject every boot-image
# address ("kernel/ramdisk addresses are not valid"). The table does report bank
# 1 correctly ('fastboot oem dump-mem-layout': the partition at DDR_START,
# 0x04000000 + 0x0c000000), and lk2nd only stages the kernel, ramdisk and tags
# in bank 1, so validate boot addresses against that bank. Bank 2 is not needed
# and is absent from the table.
DEFINES += ABOOT_DDR_RANGE_BANK1=1

# USB Mass Storage: 'fastboot oem ums [target [rw]]' re-enumerates as a USB disk
# exposing one eMMC partition (default persist) or the whole card ('full'),
# bdev-backed. Read-only unless 'rw' is given, which is allowed only for the
# persist partition; Volume-Up returns to fastboot. Pulls in app/aboot/ums.c.
DEFINES += WITH_LK2ND_UMS=1

# Also allow 'oem ums system rw' / 'userdata rw' to expose the protected Android
# partitions read-write (target_ums_allow_rw()). Off by default upstream; easy
# to corrupt a live install with, so this is a deliberate opt-in.
DEFINES += LK2ND_UMS_ALLOW_PROT_ANDROID_RW=1

# Bundle the lk2nd device DTB (lk2nd/device/dts/htcspeedy/htc-speedy.dts) so the
# device framework identifies HTC Speedy and the boot menu can come up.
LK2ND_BUNDLE_DTB := htc-speedy.dtb

# lk2nd's own on-screen boot menu (lk2nd/device/menu). The module auto-defines
# WITH_LK2ND_DEVICE_MENU=1, which compiles menu.o and enables the
# display_fastboot_menu() call in aboot. It draws over our MDP4/MDDI framebuffer
# and is navigated with the PM8058 volume keys (lk2nd/hw/gpio/pm8058.c). Not
# auto-added by lk2nd.mk here because we drive the display via cont-splash
# directly rather than via a "lk2nd/display" module. Conflicts with
# ENABLE_FBCON_DISPLAY_MSG (the menu rules.mk enforces this).
MODULES += lk2nd/device/menu

# Boot-menu "Choose Kernel" selector: when an extlinux.conf exposes more than
# one label, the menu offers a kernel picker (display_kernel_menu) built on the
# extlinux probe/list/run API. Needs the menu (above) and lk2nd/boot (EMMC_BOOT).
DEFINES += LK2ND_EXTLINUX_SELECTOR=1

include lk2nd/project/lk2nd.mk
