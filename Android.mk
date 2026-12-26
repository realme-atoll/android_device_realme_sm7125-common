#
# Copyright (C) 2021 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

LOCAL_PATH := $(call my-dir)

ifneq ($(filter sm7125 RMX2061 RMX2170 RMX3081,$(TARGET_DEVICE)),)
include $(filter-out $(LOCAL_PATH)/RealmeParts/Android.mk $(LOCAL_PATH)/removePackages/Android.mk,$(call all-makefiles-under,$(LOCAL_PATH)))

include $(CLEAR_VARS)

# Mount points
FIRMWARE_MOUNT_POINT := $(TARGET_OUT_VENDOR)/firmware_mnt
$(FIRMWARE_MOUNT_POINT): $(LOCAL_INSTALLED_MODULE)
	@echo "Creating $(FIRMWARE_MOUNT_POINT)"
	@mkdir -p $(TARGET_OUT_VENDOR)/firmware_mnt

BT_FIRMWARE_MOUNT_POINT := $(TARGET_OUT_VENDOR)/bt_firmware
$(BT_FIRMWARE_MOUNT_POINT): $(LOCAL_INSTALLED_MODULE)
	@echo "Creating $(BT_FIRMWARE_MOUNT_POINT)"
	@mkdir -p $(TARGET_OUT_VENDOR)/bt_firmware

DSP_MOUNT_POINT := $(TARGET_OUT_VENDOR)/dsp
$(DSP_MOUNT_POINT): $(LOCAL_INSTALLED_MODULE)
	@echo "Creating $(DSP_MOUNT_POINT)"
	@mkdir -p $(TARGET_OUT_VENDOR)/dsp

ALL_DEFAULT_INSTALLED_MODULES += $(FIRMWARE_MOUNT_POINT) $(BT_FIRMWARE_MOUNT_POINT) $(DSP_MOUNT_POINT)

# Symlinks
EGL_LIBRARIES := \
	libEGL_adreno.so \
	libGLESv2_adreno.so \
	libq3dtools_adreno.so

EGL_32_SYMLINKS := $(addprefix $(TARGET_OUT_VENDOR)/lib/,$(notdir $(EGL_LIBRARIES)))
$(EGL_32_SYMLINKS): $(LOCAL_INSTALLED_MODULE)
	@echo "EGL 32 lib link: $@"
	@mkdir -p $(dir $@)
	@rm -rf $@
	$(hide) ln -sf egl/$(notdir $@) $@

EGL_64_SYMLINKS := $(addprefix $(TARGET_OUT_VENDOR)/lib64/,$(notdir $(EGL_LIBRARIES)))
$(EGL_64_SYMLINKS): $(LOCAL_INSTALLED_MODULE)
	@echo "EGL lib link: $@"
	@mkdir -p $(dir $@)
	@rm -rf $@
	$(hide) ln -sf egl/$(notdir $@) $@

ALL_DEFAULT_INSTALLED_MODULES += $(EGL_32_SYMLINKS) $(EGL_64_SYMLINKS)

WIFI_FIRMWARE_SYMLINKS := \
	$(TARGET_OUT_VENDOR)/firmware/wlan/qca_cld/wlan_mac.bin \
	$(TARGET_OUT_VENDOR)/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini

$(TARGET_OUT_VENDOR)/firmware/wlan/qca_cld/wlan_mac.bin: $(LOCAL_INSTALLED_MODULE)
	@echo "WiFi firmware link: $@"
	@mkdir -p $(dir $@)
	@rm -rf $@
	$(hide) ln -sf /mnt/vendor/persist/wlan_mac.bin $@

$(TARGET_OUT_VENDOR)/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini: $(LOCAL_INSTALLED_MODULE)
	@echo "WiFi firmware link: $@"
	@mkdir -p $(dir $@)
	@rm -rf $@
	$(hide) ln -sf /vendor/etc/wifi/WCNSS_qcom_cfg.ini $@

ALL_DEFAULT_INSTALLED_MODULES += $(WIFI_FIRMWARE_SYMLINKS)

# Legacy ueventd.rc symlink for Halium 11 ueventd
VENDOR_UEVENTD_SYMLINK := $(TARGET_OUT_VENDOR)/ueventd.rc
$(VENDOR_UEVENTD_SYMLINK): $(LOCAL_INSTALLED_MODULE)
	@echo "Vendor ueventd.rc link: $@"
	@mkdir -p $(dir $@)
	@rm -rf $@
	$(hide) ln -sf /vendor/etc/ueventd.rc $@

# Qualcomm RFS symlinks required by tftp_server to serve wlanmdsp.mbn and modem FS
RFS_MSM_MPSS_DIR := $(TARGET_OUT_VENDOR)/rfs/msm/mpss
RFS_MSM_MPSS_SYMLINKS := \
	$(RFS_MSM_MPSS_DIR)/readonly/firmware \
	$(RFS_MSM_MPSS_DIR)/readonly/vendor/firmware \
	$(RFS_MSM_MPSS_DIR)/readonly/vendor/firmware_mnt \
	$(RFS_MSM_MPSS_DIR)/readwrite \
	$(RFS_MSM_MPSS_DIR)/shared \
	$(RFS_MSM_MPSS_DIR)/hlos \
	$(RFS_MSM_MPSS_DIR)/ramdumps

$(RFS_MSM_MPSS_DIR)/readonly/firmware: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /vendor/firmware_mnt $@
$(RFS_MSM_MPSS_DIR)/readonly/vendor/firmware: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /vendor/firmware $@
$(RFS_MSM_MPSS_DIR)/readonly/vendor/firmware_mnt: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /vendor/firmware_mnt $@
$(RFS_MSM_MPSS_DIR)/readwrite: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /mnt/vendor/persist/rfs/msm/mpss $@
$(RFS_MSM_MPSS_DIR)/shared: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /mnt/vendor/persist/rfs/shared $@
$(RFS_MSM_MPSS_DIR)/hlos: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /mnt/vendor/persist/hlos_rfs/shared $@
$(RFS_MSM_MPSS_DIR)/ramdumps: $(LOCAL_INSTALLED_MODULE)
	@mkdir -p $(dir $@) && rm -rf $@ && ln -sf /data/vendor/tombstones/rfs/modem $@

ALL_DEFAULT_INSTALLED_MODULES += $(VENDOR_UEVENTD_SYMLINK) $(RFS_MSM_MPSS_SYMLINKS)

endif
