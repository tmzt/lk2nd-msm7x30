# SPDX-License-Identifier: BSD-3-Clause
LOCAL_DIR := $(GET_LOCAL_DIR)
MODULES += lib/libfdt

OBJS += \
	$(LOCAL_DIR)/gpio.o \
	$(if $(filter msm7x30,$(PLATFORM)), $(LOCAL_DIR)/tlmm-msm7x30.o, $(LOCAL_DIR)/tlmm.o) \
	$(if $(filter msm7x30,$(PLATFORM)), $(LOCAL_DIR)/pm8058.o) \
	$(if $(filter dev/pmic/pm8x41, $(ALLMODULES)), $(LOCAL_DIR)/pm8x41.o) \
	$(if $(filter dev/pmic/pm8921, $(ALLMODULES)), $(LOCAL_DIR)/pm8921.o) \
