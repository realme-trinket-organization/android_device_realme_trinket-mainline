/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// Chip library for the Wi-Fi vendor service, loaded through
// /vendor/etc/wifi/vendor_hals. ath10k has no vendor interface, so this finds
// wlan0, gives the hotspot an interface beside it and sets the country code;
// the service reports the rest as unsupported.

#include <hardware_legacy/wifi_hal.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <string.h>

#include <condition_variable>
#include <functional>
#include <iterator>
#include <mutex>

namespace {

constexpr char kStation[] = "wlan0";
// The name the service picks for a hotspot that can run beside a station
constexpr char kHotspot[] = "wlan1";

// The handles the service holds are pointers to these, for the life of the
// process: one for the library, and one for each interface.
struct Hal {
    std::mutex mutex;
    std::condition_variable stop_requested;
    bool stopping = false;
} hal;
struct Interface {
    const char* name;
} interfaces[] = {{kStation}, {kHotspot}};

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
    static wifi_interface_handle list[std::size(interfaces)];
    *count = 0;
    for (Interface& interface : interfaces) {
        if (if_nametoindex(interface.name) == 0) continue;
        list[(*count)++] = reinterpret_cast<wifi_interface_handle>(&interface);
    }
    *handles = list;
    return WIFI_SUCCESS;
}

wifi_error getInterfaceName(wifi_interface_handle handle, char* name, size_t size) {
    const auto* interface = reinterpret_cast<const Interface*>(handle);
    if (strlcpy(name, interface->name, size) >= size) return WIFI_ERROR_INVALID_ARGS;
    return WIFI_SUCCESS;
}

// Sends one nl80211 command and waits for the kernel's answer. <fill> adds the
// attributes.
bool sendCommand(uint8_t command, const std::function<bool(nl_msg*)>& fill) {
    nl_sock* socket = nl_socket_alloc();
    nl_msg* message = nlmsg_alloc();
    int family = -1;
    if (socket != nullptr && message != nullptr && genl_connect(socket) == 0) {
        family = genl_ctrl_resolve(socket, NL80211_GENL_NAME);
    }
    const bool done =
            family >= 0 &&
            genlmsg_put(message, NL_AUTO_PORT, NL_AUTO_SEQ, family, 0, 0, command, 0) != nullptr &&
            fill(message) && nl_send_auto(socket, message) >= 0 && nl_wait_for_ack(socket) == 0;
    nlmsg_free(message);
    nl_socket_free(socket);
    return done;
}

// Android fails a 5 GHz hotspot when this does.
wifi_error setCountryCode(wifi_interface_handle, const char* code) {
    const bool done = sendCommand(NL80211_CMD_REQ_SET_REG, [code](nl_msg* message) {
        return nla_put_string(message, NL80211_ATTR_REG_ALPHA2, code) == 0;
    });
    return done ? WIFI_SUCCESS : WIFI_ERROR_UNKNOWN;
}

// The service also asks for the station, which the driver made already.
wifi_error createInterface(wifi_handle, const char* name, wifi_interface_type type) {
    if (if_nametoindex(name) != 0) return WIFI_SUCCESS;
    if (strcmp(name, kHotspot) != 0 || type != WIFI_INTERFACE_TYPE_AP) {
        return WIFI_ERROR_NOT_SUPPORTED;
    }
    const unsigned int station = if_nametoindex(kStation);
    const bool done = station != 0 && sendCommand(NL80211_CMD_NEW_INTERFACE, [&](nl_msg* message) {
                          return nla_put_u32(message, NL80211_ATTR_IFINDEX, station) == 0 &&
                                 nla_put_string(message, NL80211_ATTR_IFNAME, name) == 0 &&
                                 nla_put_u32(message, NL80211_ATTR_IFTYPE, NL80211_IFTYPE_AP) == 0;
                      });
    return done ? WIFI_SUCCESS : WIFI_ERROR_UNKNOWN;
}

wifi_error deleteInterface(wifi_handle, const char* name) {
    if (strcmp(name, kHotspot) != 0) return WIFI_ERROR_NOT_SUPPORTED;
    const unsigned int hotspot = if_nametoindex(name);
    const bool done =
            hotspot == 0 || sendCommand(NL80211_CMD_DEL_INTERFACE, [hotspot](nl_msg* message) {
                return nla_put_u32(message, NL80211_ATTR_IFINDEX, hotspot) == 0;
            });
    return done ? WIFI_SUCCESS : WIFI_ERROR_UNKNOWN;
}

}  // namespace

wifi_error init_wifi_vendor_hal_func_table(wifi_hal_fn* fn) {
    fn->wifi_initialize = initialize;
    fn->wifi_event_loop = eventLoop;
    fn->wifi_cleanup = cleanup;
    fn->wifi_get_ifaces = getInterfaces;
    fn->wifi_get_iface_name = getInterfaceName;
    fn->wifi_set_country_code = setCountryCode;
    fn->wifi_virtual_interface_create = createInterface;
    fn->wifi_virtual_interface_delete = deleteInterface;
    return WIFI_SUCCESS;
}
