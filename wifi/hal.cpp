/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// Chip library for the Wi-Fi vendor service, loaded through
// /vendor/etc/wifi/vendor_hals. ath10k has no vendor interface, so this finds
// wlan0 and sets the country code; the service reports the rest as
// unsupported.

#include <hardware_legacy/wifi_hal.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <string.h>

#include <condition_variable>
#include <mutex>

namespace {

constexpr char kInterface[] = "wlan0";

// The handles the service holds are pointers to these. There is one of each,
// for the life of the process.
struct Hal {
    std::mutex mutex;
    std::condition_variable stop_requested;
    bool stopping = false;
} hal;
int station;

wifi_error initialize(wifi_handle* handle) {
    std::lock_guard<std::mutex> lock(hal.mutex);
    hal.stopping = false;
    *handle = reinterpret_cast<wifi_handle>(&hal);
    return WIFI_SUCCESS;
}

// The service runs this on a thread of its own until cleanup().
void eventLoop(wifi_handle) {
    std::unique_lock<std::mutex> lock(hal.mutex);
    hal.stop_requested.wait(lock, [] { return hal.stopping; });
}

void cleanup(wifi_handle handle, wifi_cleaned_up_handler cleaned_up) {
    {
        std::lock_guard<std::mutex> lock(hal.mutex);
        hal.stopping = true;
    }
    hal.stop_requested.notify_all();
    cleaned_up(handle);
}

wifi_error getInterfaces(wifi_handle, int* count, wifi_interface_handle** handles) {
    static wifi_interface_handle list[] = {reinterpret_cast<wifi_interface_handle>(&station)};
    *count = if_nametoindex(kInterface) != 0 ? 1 : 0;
    *handles = list;
    return WIFI_SUCCESS;
}

wifi_error getInterfaceName(wifi_interface_handle, char* name, size_t size) {
    if (strlcpy(name, kInterface, size) >= size) return WIFI_ERROR_INVALID_ARGS;
    return WIFI_SUCCESS;
}

// Android fails a 5 GHz hotspot when this does.
wifi_error setCountryCode(wifi_interface_handle, const char* code) {
    nl_sock* socket = nl_socket_alloc();
    nl_msg* message = nlmsg_alloc();
    wifi_error result = WIFI_ERROR_UNKNOWN;
    int family = -1;
    if (socket != nullptr && message != nullptr && genl_connect(socket) == 0) {
        family = genl_ctrl_resolve(socket, NL80211_GENL_NAME);
    }
    if (family >= 0 &&
        genlmsg_put(message, NL_AUTO_PORT, NL_AUTO_SEQ, family, 0, 0, NL80211_CMD_REQ_SET_REG, 0) !=
                nullptr &&
        nla_put_string(message, NL80211_ATTR_REG_ALPHA2, code) == 0 &&
        nl_send_auto(socket, message) >= 0 && nl_wait_for_ack(socket) == 0) {
        result = WIFI_SUCCESS;
    }
    nlmsg_free(message);
    nl_socket_free(socket);
    return result;
}

}  // namespace

wifi_error init_wifi_vendor_hal_func_table(wifi_hal_fn* fn) {
    fn->wifi_initialize = initialize;
    fn->wifi_event_loop = eventLoop;
    fn->wifi_cleanup = cleanup;
    fn->wifi_get_ifaces = getInterfaces;
    fn->wifi_get_iface_name = getInterfaceName;
    fn->wifi_set_country_code = setCountryCode;
    return WIFI_SUCCESS;
}
