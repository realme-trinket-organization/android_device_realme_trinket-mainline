/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// AOSP's Wi-Fi vendor service with one lookup replaced: the factory address.
// The stock one is the driver's permanent address, which ath10k makes up at
// each boot, and Android keeps the first answer for good. Ours is the address
// the modem keeps, published by set_wlan_address.sh. The hotspot runs beside
// the station and needs one of its own.

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <wifi_system/interface_tool.h>

#include "wifi.h"
#include "wifi_feature_flags.h"
#include "wifi_legacy_hal_factory.h"
#include "wifi_mode_controller.h"

using aidl::android::hardware::wifi::Wifi;
using aidl::android::hardware::wifi::feature_flags::WifiFeatureFlags;
using aidl::android::hardware::wifi::legacy_hal::WifiLegacyHalFactory;
using aidl::android::hardware::wifi::mode_controller::WifiModeController;

namespace {

class ModemAddressInterfaceTool : public android::wifi_system::InterfaceTool {
  public:
    // All zeros means unknown: Android then asks again later.
    std::array<uint8_t, ETH_ALEN> GetFactoryMacAddress(const char* interface) override {
        const std::string value = android::base::GetProperty("vendor.wlan.factory_address", "");
        std::array<uint8_t, ETH_ALEN> address = {};
        int end = 0;
        if (sscanf(value.c_str(), "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx%n", &address[0], &address[1],
                   &address[2], &address[3], &address[4], &address[5], &end) != ETH_ALEN ||
            end != static_cast<int>(value.size())) {
            return {};
        }
        // The same address, marked as not assigned by the manufacturer
        if (strcmp(interface, "wlan0") != 0) address[0] |= 0x02;
        return address;
    }
};

}  // namespace

int main(int /*argc*/, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::SYSTEM));

    ABinderProcess_setThreadPoolMaxThreadCount(1);

    const auto iface_tool = std::make_shared<ModemAddressInterfaceTool>();
    auto service = ndk::SharedRefBase::make<Wifi>(
            iface_tool, std::make_shared<WifiLegacyHalFactory>(iface_tool),
            std::make_shared<WifiModeController>(), std::make_shared<WifiFeatureFlags>());
    const std::string instance = std::string(Wifi::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(service->asBinder().get(), instance.c_str()), STATUS_OK)
            << "Failed to register the Wi-Fi vendor service";

    ABinderProcess_startThreadPool();
    ABinderProcess_joinThreadPool();
    return 0;
}
