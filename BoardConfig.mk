#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

USES_DEVICE_REALME_TRINKET_MAINLINE := true

# Inherit from mainline/qcom-common
include device/mainline/qcom-common/BoardConfigMainlineQcomCommon.mk

# A/B
AB_OTA_UPDATER := false

# Boot image
BOARD_BOOT_HEADER_VERSION := 1
BOARD_KERNEL_BASE := 0x00000000
BOARD_KERNEL_PAGESIZE := 4096
BOARD_MKBOOTIMG_ARGS += \
    --header_version $(BOARD_BOOT_HEADER_VERSION) \
    --kernel_offset 0x00008000 \
    --ramdisk_offset 0x01000000 \
    --tags_offset 0x00000100

# Boot parameters (header version 1 has no bootconfig)
# The bootloader passes on the first 511 characters only.
ifeq ($(TARGET_INITIAL_BRINGUP),true)
# boot_devices=any from mainline/common comes first and wins, so the SoC's
# boot_devices would only take room.
MAINLINE_QCOM_SOC_ANDROIDBOOT_PARAMS := \
    $(filter-out androidboot.boot_devices=%,$(MAINLINE_QCOM_SOC_ANDROIDBOOT_PARAMS))
endif
BOARD_KERNEL_CMDLINE := \
    $(MAINLINE_COMMON_ANDROIDBOOT_PARAMS) \
    $(MAINLINE_COMMON_KERNEL_PARAMS) \
    $(MAINLINE_QCOM_SOC_ANDROIDBOOT_PARAMS) \
    $(MAINLINE_QCOM_SOC_KERNEL_PARAMS) \
    androidboot.hardware=realme_trinket \
    androidboot.verifiedbootstate=orange \
    console=tty0 \
    pd_ignore_unused \
    regulator_ignore_unused

# Display
TARGET_SCREEN_DENSITY := 320

# Filesystem
TARGET_USERIMAGES_USE_EXT4 := true

# Kernel
BOARD_KERNEL_APPEND_DTBS := qcom/sm6125-realme-trinket.dtb
BOARD_KERNEL_IMAGE_NAME := Image.gz
TARGET_KERNEL_CONFIG := \
    gki_defconfig \
    realme_trinket.config
TARGET_KERNEL_SOURCE := kernel/realme/trinket-mainline

# Kernel - overlay image
BOARD_DTBO_CFG := $(DEVICE_PATH)/configs/dtboimg.cfg
BOARD_INCLUDE_RECOVERY_DTBO := true
BOARD_KERNEL_SEPARATED_DTBO := true

# OTA
TARGET_OTA_ASSERT_DEVICE := realme_trinket_mainline,realme_trinket,RMX1911,RMX1919,RMX1925,RMX1927,RMX1929,RMX2030,RMX2031,RMX2032

# Partitions
BOARD_USES_METADATA_PARTITION := true

BOARD_BOOTIMAGE_PARTITION_SIZE := 67108864
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_CACHEIMAGE_PARTITION_SIZE := 268435456
BOARD_DTBOIMG_PARTITION_SIZE := 25165824
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 67108864

# Partitions - dynamic
DLKM_PARTITIONS := system_dlkm vendor_dlkm
SSI_PARTITIONS := product system system_ext
TREBLE_PARTITIONS := odm vendor
ALL_PARTITIONS := $(DLKM_PARTITIONS) $(SSI_PARTITIONS) $(TREBLE_PARTITIONS)

BOARD_SUPER_PARTITION_BLOCK_DEVICES := system vendor
BOARD_SUPER_PARTITION_METADATA_DEVICE := system
BOARD_SUPER_PARTITION_SYSTEM_DEVICE_SIZE := 5114429440
BOARD_SUPER_PARTITION_VENDOR_DEVICE_SIZE := 1452277760
BOARD_SUPER_PARTITION_SIZE := $(shell expr $(BOARD_SUPER_PARTITION_SYSTEM_DEVICE_SIZE) + $(BOARD_SUPER_PARTITION_VENDOR_DEVICE_SIZE))

BOARD_SUPER_PARTITION_GROUPS := realme_trinket_dynpart
BOARD_REALME_TRINKET_DYNPART_SIZE := $(shell expr $(BOARD_SUPER_PARTITION_SIZE) - 4194304)
BOARD_REALME_TRINKET_DYNPART_PARTITION_LIST := $(ALL_PARTITIONS)

$(foreach p, $(DLKM_PARTITIONS), \
    $(eval BOARD_USES_$(call to-upper, $(p))IMAGE := true))

$(foreach p, $(call to-upper, $(ALL_PARTITIONS)), \
    $(eval BOARD_$(p)IMAGE_EXTFS_INODE_COUNT := -1) \
    $(eval BOARD_$(p)IMAGE_FILE_SYSTEM_TYPE := ext4) \
    $(eval BOARD_$(p)IMAGE_PARTITION_RESERVED_SIZE := 67108864) \
    $(eval TARGET_COPY_OUT_$(p) := $(call to-lower, $(p))))

# Properties
TARGET_VENDOR_PROP += $(DEVICE_PATH)/properties/vendor.prop

# Recovery
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/configs/fstab.realme_trinket
# simpledrm only takes the format of the bootloader's framebuffer
TARGET_RECOVERY_PIXEL_FORMAT := BGRX_8888
# The screen flickers until it is switched off and on once after the bootloader
TARGET_RECOVERY_UI_BLANK_UNBLANK_ON_INIT := true
# The panel driver names the backlight after the DSI device, on every panel
TARGET_RECOVERY_UI_BRIGHTNESS_FILE := /sys/class/backlight/5e94000.dsi.0/brightness
TARGET_RECOVERY_UI_MAX_BRIGHTNESS_FILE := /sys/class/backlight/5e94000.dsi.0/max_brightness

# SELinux
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor

# Wi-Fi: one station or one hotspot, both on wlan0
WIFI_HAL_INTERFACE_COMBINATIONS := {{{STA}, 1}}, {{{AP}, 1}}
