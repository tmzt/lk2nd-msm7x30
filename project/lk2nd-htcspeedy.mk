# SPDX-License-Identifier: BSD-3-Clause
TARGET := htcspeedy

# HTC Speedy boots from eMMC.
EMMC_BOOT := 1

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
DEFINES += LK2ND_INIT_REBOOT_TO_FASTBOOT=1

include lk2nd/project/lk2nd.mk
