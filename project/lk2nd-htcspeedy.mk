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

# Display (MDP4 + MDDI) bring-up reuses HBOOT's live panel and is still in
# progress; build display-off for now.
ENABLE_DISPLAY := 0

# Bring-up debugging without a display:
#  - mirror the boot log into a Linux-readable ramoops/pstore "console" region
#    that survives a warm reboot (set your Linux ramoops "reg" to match, with
#    ecc-size=0). Adjust BASE/SIZE to a reserved region on your device.
#  - reboot back to HBOOT fastboot at the end of init so we can re-flash without
#    pulling the battery (and confirm init ran).
DEFINES += LK2ND_RAMOOPS_CONSOLE_BASE=0x2FC00000
DEFINES += LK2ND_RAMOOPS_CONSOLE_SIZE=0x40000
# Reboot-to-fastboot + bring-up instrumentation. On: lk2nd fires the handoff
# beacon then reboots to fastboot (instead of jumping), so a non-booting
# handoff is recoverable and the ramoops log is captured.
DEFINES += LK2ND_INIT_REBOOT_TO_FASTBOOT=1

# The SMEM RAM partition table on this HTC msm7x30 does not describe the usable
# DDR layout: 'fastboot oem dump-mem-layout' reports ddr_start=0/ddr_size=0
# (the entries aren't in the v1/v2 format lk's parser reads). cmd_boot() and
# boot_linux_from_mmc() validate the boot image's kernel/ramdisk/tags addresses
# with check_ddr_addr_range_bound(), which uses that empty [0,0] window and so
# rejects every address ("kernel/ramdisk addresses are not valid" -> fastboot
# boot fails). Trust the image's addresses like HBOOT does -- the paired
# check_aboot_addr_range_overlap() still keeps it clear of lk2nd's own memory.
# (Same root cause as the hardcoded DDR_START and the no-op target_dev_tree_mem.)
DEFINES += ABOOT_IGNORE_DDR_RANGE_CHECK=1

include lk2nd/project/lk2nd.mk
