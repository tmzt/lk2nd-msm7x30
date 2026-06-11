LOCAL_DIR := $(GET_LOCAL_DIR)

ARCH    := arm
ARM_CPU := cortex-a8
CPU     := generic

DEFINES += ARM_CPU_CORE_SCORPION

# Select the msm7x30-specific code paths in msm_shared (proc_comm, smem, etc.).
DEFINES += PLATFORM_MSM7X30=1

MMC_SLOT        := 2

DEFINES += WITH_CPU_EARLY_INIT=1 WITH_CPU_WARM_BOOT=1 \
	   MMC_SLOT=$(MMC_SLOT) MDP4=1

INCLUDES += -I$(LOCAL_DIR)/include -I$(LK_TOP_DIR)/target/$(TARGET)/include

DEVS += fbcon
MODULES += dev/fbcon

OBJS += \
	$(LOCAL_DIR)/arch_init.o \
	$(LOCAL_DIR)/platform.o \
	$(LOCAL_DIR)/interrupts.o \
	$(LOCAL_DIR)/gpio.o \
	$(LOCAL_DIR)/panel.o \
	$(LOCAL_DIR)/panel_sharp_wvga.o \
	$(LOCAL_DIR)/acpuclock.o \
	$(LOCAL_DIR)/remote_spinlock.o

ifeq ($(ENABLE_TRUSTZONE),1)
	ifeq ($(ENABLE_ROMLITE_LOCAL_TEST), 1)
		LINKER_SCRIPT += $(BUILDDIR)/trustzone-test-system-onesegment.ld
	else
		LINKER_SCRIPT += $(BUILDDIR)/trustzone-system-onesegment.ld
	endif
else
	LINKER_SCRIPT += $(BUILDDIR)/system-onesegment.ld
endif

include platform/msm_shared/rules.mk

# The modern shared app/aboot, kernel/main and smem reference board/scm helpers
# (board_hardware_id, board_soc_version, get_canary, scm_elexec_call,
# is_secure_boot_enable). board/regulator come from msm_shared; SCM, however, is
# secure-world (smc) which msm7x30 has no monitor for -- so build a minimal local
# no-op stub (scm_stub.c) instead of platform/msm_shared/scm.c.
OBJS += \
	platform/msm_shared/board.o \
	platform/msm7x30/scm_stub.o \
	platform/msm_shared/regulator.o

# Make sure the real (smc-issuing) scm.o never sneaks back into the link.
OBJS := $(filter-out %/msm_shared/scm.o, $(OBJS))

# msm7x30 uses the ARM VIC, not the QGIC. platform/msm_shared/rules.mk adds
# qgic_common.o to the base OBJS unconditionally (it references MSM_GIC_DIST_BASE,
# which is undefined on msm7x30); drop it and rely on the platform's VIC
# implementation in platform/msm7x30/interrupts.c.
OBJS := $(filter-out %/qgic_common.o, $(OBJS))

