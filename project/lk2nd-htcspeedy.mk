# SPDX-License-Identifier: BSD-3-Clause
TARGET := htcspeedy

# HTC Speedy boots from eMMC.
EMMC_BOOT := 1

# Display (MDP4 + MDDI) bring-up reuses HBOOT's live panel and is still in
# progress; build display-off for now.
ENABLE_DISPLAY := 0

include lk2nd/project/lk2nd.mk
