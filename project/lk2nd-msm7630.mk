# SPDX-License-Identifier: BSD-3-Clause
TARGET := msm7630_surf

# HTC Speedy (and other msm7x30 devices) boot from eMMC
EMMC_BOOT := 1

# Display bring-up (MDP4 + MDDI) is deferred; platform/msm7x30 sets MDP4=1 which
# makes platform/msm_shared/rules.mk insist on an explicit ENABLE_DISPLAY=0 until
# the display path is wired for this target.
ENABLE_DISPLAY := 0

include lk2nd/project/lk2nd.mk
