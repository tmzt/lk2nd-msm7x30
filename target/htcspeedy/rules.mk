LOCAL_DIR := $(GET_LOCAL_DIR)

INCLUDES += -I$(LOCAL_DIR)/include -I$(LK_TOP_DIR)/platform/msm_shared  -I$(LK_TOP_DIR)/platform/msm7x30

PLATFORM := msm7x30

# lk runs from 0x00100000, NOT 0x0: the low 0x0-0x00100000 is shared with the
# ARM9/modem (exception vectors + modem data), so relocating lk there corrupts
# it. (Matches dima's 7x30 MEMBASE.)
MEMBASE := 0x00100000 # EBI
MEMSIZE := 0x00100000 # 1MB

BASE_ADDR            := 0x00200000

TAGS_ADDR            := BASE_ADDR+0x00000100
KERNEL_ADDR          := BASE_ADDR+0x00008000
RAMDISK_ADDR         := BASE_ADDR+0x01000000
SCRATCH_ADDR         := 0x08008000
FASTBOOT_BUF_SIZE    := 0x10000000
LCDC_FB_ADDR         := 0x08008000

KEYS_USE_GPIO_KEYPAD := 1

# HTC Speedy uses MDP4 + MDDI (command-mode Novatek panel), not LCDC. M1 reuses
# HBOOT's live panel via the legacy display_init() -> mdp4_mddi_init() path.
#
# lk2nd/project/base.mk forces ENABLE_DISPLAY=0 unless LK2ND_DISPLAY (the
# lk2nd/display framework) is selected; we don't use that framework, so
# re-assert it here (target rules.mk is processed after base.mk).
ENABLE_DISPLAY := 1

ifneq ($(ENABLE_DISPLAY),0)
DEFINES += DISPLAY_SPLASH_SCREEN=1
DEFINES += DISPLAY_TYPE_MDDI=1
DEFINES += DISPLAY_TYPE_LCDC=0
# Use the MDP4 -> MDDI scanout (mdp4_mddi.c) rather than the legacy mddi.c
# controller-DMA path; the panel/link/clocks are already up from HBOOT.
DEFINES += MDP4_MDDI=1
MODULES += dev/fbcon
# Borrow only cont-splash's refresh (a throttled thread that owns
# fbcon update_start and kicks our mdp4_mddi_kickoff) -- the rest of the setup
# stays in mdp4_mddi.c. Not the full cont-splash framework (Option A).
INCLUDES += -I$(LK_TOP_DIR)/lk2nd/display/cont-splash
OBJS += lk2nd/display/cont-splash/refresh.o
endif
DEFINES += MMC_BOOT_ADM=0
DEFINES += TARGET_USES_RSPIN_LOCK=0
DEFINES += USE_PCOM_SECBOOT=1

MODULES += \
	dev/keys \
	dev/ssbi \
	lib/ptable

DEFINES += \
	SDRAM_SIZE=$(MEMSIZE) \
	MEMSIZE=$(MEMSIZE) \
	MEMBASE=$(MEMBASE) \
	BASE_ADDR=$(BASE_ADDR) \
	TAGS_ADDR=$(TAGS_ADDR) \
	KERNEL_ADDR=$(KERNEL_ADDR) \
	RAMDISK_ADDR=$(RAMDISK_ADDR) \
	SCRATCH_ADDR=$(SCRATCH_ADDR) \
	FASTBOOT_BUF_SIZE=$(FASTBOOT_BUF_SIZE) \
	LCDC_FB_ADDR=$(LCDC_FB_ADDR)


OBJS += \
	$(LOCAL_DIR)/init.o \
	$(LOCAL_DIR)/atags.o \
	$(LOCAL_DIR)/keypad.o
