#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

DEVICE_PATH := device/realme/realme_trinket_mainline

# Initial bringup
TARGET_INITIAL_BRINGUP := true

# Inherit from the proprietary files
$(call inherit-product, vendor/realme/realme_trinket_mainline/realme_trinket_mainline-vendor.mk)

# Inherit from mainline/qcom-common
$(call inherit-product, device/mainline/qcom-common/mainline_qcom-common.mk)

# AAPT
PRODUCT_AAPT_PREF_CONFIG := xhdpi

# Bluetooth: the WCN3990, with its firmware on the bluetooth partition and the
# address the modem keeps
TARGET_BLUETOOTH_HAL := default-aidl
PRODUCT_PACKAGES += \
    bdaddr \
    set_bt_address \
    symlink_firmware_qca \
    vendor_bt_firmware_mountpoint

# The driver waits for that partition: see init.realme_trinket.rc
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/modules.blocklist:$(TARGET_COPY_OUT_VENDOR_DLKM)/lib/modules/modules.blocklist

# Boot animation
TARGET_SCREEN_WIDTH := 720
TARGET_SCREEN_HEIGHT := 1600

# Dalvik heap
$(call inherit-product, frameworks/native/build/phone-xhdpi-4096-dalvik-heap.mk)

# Disable
TARGET_SUPPORTS_SUSPEND ?= false

# Audio
# The card's ALSA UCM profile: how to switch between its outputs and the mic
PRODUCT_COPY_FILES += \
    $(foreach f,realme-trinket HiFi,\
        $(DEVICE_PATH)/configs/audio/ucm/$(f).conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/conf.d/sm6125/$(f).conf)

# Calls
# init turns the sound card's voice switch with it
PRODUCT_PACKAGES += \
    tinymix.vendor

# Dynamic partitions
PRODUCT_USE_DYNAMIC_PARTITIONS := true

# Firmware
# The audio DSP and the modem load theirs from the modem partition
PRODUCT_PACKAGES += \
    symlink_firmware_realme_trinket_image

# Graphics
TARGET_GRAPHICS := mesa
TARGET_GRAPHICS_COMPOSER_HAL := drm_hwcomposer

# HIDL
PRODUCT_PACKAGES += \
    vndservicemanager

# Images
PRODUCT_BUILD_BOOT_IMAGE := true
PRODUCT_BUILD_RAMDISK_IMAGE := true
PRODUCT_BUILD_RECOVERY_IMAGE := true

# Init
PRODUCT_PACKAGES += \
    fstab.realme_trinket \
    fstab.realme_trinket.ramdisk \
    init.realme_trinket.rc \
    ueventd.realme_trinket.rc

PRODUCT_PACKAGES += \
    use_memfd.rc \
    zram.rc

# Kernel
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Modem
# Puts together the NV file the modem asks the storage service for
PRODUCT_PACKAGES += \
    oppo_nv_compose

# tools/check_modem.sh lists the modem's services with it
PRODUCT_PACKAGES_DEBUG += \
    qrtr-lookup

# Overlays
DEVICE_PACKAGE_OVERLAYS += \
    $(LOCAL_PATH)/overlay

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_ODM)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml

# Scoped Storage
$(call inherit-product, $(SRC_TARGET_DIR)/product/emulated_storage.mk)

# Shipping API level
TARGET_FOLLOWS_LATEST_SHIPPING_API_LEVEL := true

# SoC
TARGET_QCOM_SOC := sm6125

# Soong namespaces
PRODUCT_SOONG_NAMESPACES += \
    $(DEVICE_PATH) \
    kernel/mainline/configs

# Telephony: the QMI radio HAL
PRODUCT_PACKAGES += \
    android.hardware.radio-service.qmi

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.telephony.calling.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.calling.xml \
    frameworks/native/data/etc/android.hardware.telephony.data.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.data.xml \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml \
    frameworks/native/data/etc/android.hardware.telephony.ims.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.ims.xml \
    frameworks/native/data/etc/android.hardware.telephony.messaging.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.messaging.xml \
    frameworks/native/data/etc/android.hardware.telephony.radio.access.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.radio.access.xml \
    frameworks/native/data/etc/android.hardware.telephony.subscription.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.subscription.xml

# Telephony: VoLTE, with IMS in Android and the call audio with it
PRODUCT_PACKAGES += \
    ImsMediaService \
    ImsStack \
    libimsmedia \
    preinstalled-packages-imsmedia.xml

# VINTF
TARGET_FOLLOWS_LATEST_VINTF_TARGET_LEVEL := true

# Wi-Fi: the WCN3990. The modem runs its firmware; the board data is the
# phone's own, on the modem partition. wlan0 gets the address the modem keeps.
# Android needs a vendor service to restart Wi-Fi after a hotspot.
PRODUCT_PACKAGES += \
    RealmeTrinketWifiOverlay \
    android.hardware.wifi-service.realme_trinket \
    firmware_ath10k_WCN3990_hw1.0_firmware-5.bin \
    libwifi-hal-realme_trinket \
    set_wlan_address \
    symlink_firmware_ath10k_board \
    wifi_vendor_hals_realme_trinket \
    wlanaddr
