/*
 * Data: WDS/WDA/DPM over the IPA (QMAP) data path.
 *
 * One-time data path setup (DPM open port, WDA data format) and the rmnet
 * link are tunable with properties, defaults follow what worked by hand on
 * this modem:
 *   persist.vendor.qmiril.data.ipa_iface   rmnet_ipa0   (IPA netdev)
 *   persist.vendor.qmiril.data.ifname      rmnet_data0  (rmnet mux netdev)
 *   persist.vendor.qmiril.data.mux_id      1
 *   persist.vendor.qmiril.data.ep_iface    1            (embedded endpoint)
 *   persist.vendor.qmiril.data.hw_rx/hw_tx from the IPA driver, else 4 / 5
 *   persist.vendor.qmiril.data.qmap        1            (0: raw IP, no mux)
 *   persist.vendor.qmiril.data.dl_proto    QMAPv4 when the IPA driver offloads
 *                                          checksums in that format, else QMAP
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "qmiril"

#include "RadioData.h"

#include <arpa/inet.h>
#include <linux/if_addr.h>
#include <linux/if_link.h>
#include <algorithm>
#include <array>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <optional>

#include <aidl/android/hardware/radio/RadioConst.h>
#include <aidl/android/hardware/radio/data/ApnTypes.h>
#include <android-base/properties.h>
#include <android-base/stringprintf.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>
#include <libminradio/debug.h>
#include <libminradio/response.h>

#define RADIO_MODULE "Data"

namespace oneplus2::radio {

using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::RadioConst;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::android::base::EndsWithIgnoreCase;
using ::android::base::GetIntProperty;
using ::android::base::GetProperty;
using ::android::base::StringPrintf;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::data;
constexpr auto ok = &ScopedAStatus::ok;

static std::string prop(const char* name, const char* def) {
    return GetProperty(std::string("persist.vendor.qmiril.data.") + name, def);
}
static int propInt(const char* name, int def) {
    return GetIntProperty(std::string("persist.vendor.qmiril.data.") + name, def);
}

/* ---------------- netdev helpers ---------------- */

static bool setIfUp(const std::string& ifname, bool up, int mtu = 0) {
    android::base::unique_fd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (fd < 0) return false;
    struct ifreq ifr = {};
    strlcpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ);
    if (mtu > 0) {
        ifr.ifr_mtu = mtu;
        if (ioctl(fd, SIOCSIFMTU, &ifr) < 0) PLOG(WARNING) << "SIOCSIFMTU " << ifname;
    }
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
        PLOG(ERROR) << "SIOCGIFFLAGS " << ifname;
        return false;
    }
    if (up)
        ifr.ifr_flags |= IFF_UP;
    else
        ifr.ifr_flags &= ~IFF_UP;
    if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0) {
        PLOG(ERROR) << "SIOCSIFFLAGS " << ifname;
        return false;
    }
    return true;
}

/* ip addr add/del <ip>/<prefix> dev <ifname> (host-order ip). Android (netd)
 * only installs routes and DNS on cellular links; the address is ours. */
static bool ifAddrRaw(const std::string& ifname, int family, const void* addr, size_t len,
                      int prefix, bool add);

static bool ifAddr(const std::string& ifname, uint32_t ip, int prefix, bool add) {
    uint32_t be = htonl(ip);
    return ifAddrRaw(ifname, AF_INET, &be, sizeof(be), prefix, add);
}

/* IPv6: the modem assigns the address; there is no DAD to wait for */
static bool ifAddr6(const std::string& ifname, const std::array<uint8_t, 16>& ip6, int prefix,
                    bool add) {
    return ifAddrRaw(ifname, AF_INET6, ip6.data(), ip6.size(), prefix, add);
}

static bool ifAddrRaw(const std::string& ifname, int family, const void* addr, size_t len,
                      int prefix, bool add) {
    unsigned idx = if_nametoindex(ifname.c_str());
    if (idx == 0) return false;
    android::base::unique_fd fd(socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE));
    if (fd < 0) return false;
    struct {
        struct nlmsghdr nh;
        struct ifaddrmsg ifa;
        char buf[64];
    } req = {};
    req.nh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifaddrmsg));
    req.nh.nlmsg_type = add ? RTM_NEWADDR : RTM_DELADDR;
    req.nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | (add ? NLM_F_CREATE | NLM_F_REPLACE : 0);
    req.ifa.ifa_family = family;
    req.ifa.ifa_prefixlen = prefix;
    req.ifa.ifa_scope = RT_SCOPE_UNIVERSE;
    req.ifa.ifa_index = idx;
    if (family == AF_INET6) req.ifa.ifa_flags = IFA_F_NODAD;
    for (int type : {IFA_LOCAL, IFA_ADDRESS}) {
        auto* rta = reinterpret_cast<struct rtattr*>(reinterpret_cast<char*>(&req) +
                                                     NLMSG_ALIGN(req.nh.nlmsg_len));
        rta->rta_type = type;
        rta->rta_len = RTA_LENGTH(len);
        memcpy(RTA_DATA(rta), addr, len);
        req.nh.nlmsg_len = NLMSG_ALIGN(req.nh.nlmsg_len) + RTA_ALIGN(rta->rta_len);
    }
    if (send(fd, &req, req.nh.nlmsg_len, 0) < 0) {
        PLOG(ERROR) << "netlink send (addr)";
        return false;
    }
    char reply[512];
    ssize_t n = recv(fd, reply, sizeof(reply), 0);
    if (n < 0) return false;
    auto* nh = reinterpret_cast<struct nlmsghdr*>(reply);
    if (nh->nlmsg_type == NLMSG_ERROR) {
        auto* e = static_cast<struct nlmsgerr*>(NLMSG_DATA(nh));
        if (e->error != 0) {
            LOG(ERROR) << (add ? "add" : "del") << " address on " << ifname << ": "
                       << strerror(-e->error);
            return false;
        }
    }
    return true;
}

static int getIfMtu(const std::string& ifname) {
    android::base::unique_fd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (fd < 0) return 0;
    struct ifreq ifr = {};
    strlcpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ);
    if (ioctl(fd, SIOCGIFMTU, &ifr) < 0) return 0;
    return ifr.ifr_mtu;
}

struct NlReq {
    struct nlmsghdr nh;
    struct ifinfomsg ifi;
    char buf[512];
};

static struct rtattr* addAttr(NlReq* req, int type, const void* data, size_t len) {
    auto* rta = reinterpret_cast<struct rtattr*>(reinterpret_cast<char*>(req) +
                                                 NLMSG_ALIGN(req->nh.nlmsg_len));
    rta->rta_type = type;
    rta->rta_len = RTA_LENGTH(len);
    if (len) memcpy(RTA_DATA(rta), data, len);
    req->nh.nlmsg_len = NLMSG_ALIGN(req->nh.nlmsg_len) + RTA_ALIGN(rta->rta_len);
    return rta;
}

static void endNest(NlReq* req, struct rtattr* nest) {
    nest->rta_len = reinterpret_cast<char*>(req) + req->nh.nlmsg_len - reinterpret_cast<char*>(nest);
}

/*
 * IPA 4.x before 4.5 is set up for checksum offload with MAPv4 headers in both
 * directions; the driver says so in sysfs.
 */
static QmiWdaDataAggregationProtocol dlProtocol() {
    const bool mapv4 = ipaAttribute("feature/rx_offload") == "MAPv4";
    return static_cast<QmiWdaDataAggregationProtocol>(
            propInt("dl_proto", mapv4 ? QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAPV4
                                      : QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAP));
}

/* ip link add link <parent> name <name> type rmnet mux_id <id> */
static bool createRmnet(const std::string& parent, const std::string& name, uint16_t muxId) {
    if (if_nametoindex(name.c_str()) != 0) return true;
    unsigned parentIdx = if_nametoindex(parent.c_str());
    if (parentIdx == 0) {
        LOG(ERROR) << "rmnet parent " << parent << " does not exist";
        return false;
    }
    android::base::unique_fd fd(socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE));
    if (fd < 0) return false;

    NlReq req = {};
    req.nh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
    req.nh.nlmsg_type = RTM_NEWLINK;
    req.nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_EXCL | NLM_F_ACK;
    req.ifi.ifi_family = AF_UNSPEC;
    uint32_t link = parentIdx;
    addAttr(&req, IFLA_LINK, &link, sizeof(link));
    addAttr(&req, IFLA_IFNAME, name.c_str(), name.size() + 1);
    auto* linkinfo = addAttr(&req, IFLA_LINKINFO, nullptr, 0);
    addAttr(&req, IFLA_INFO_KIND, "rmnet", 6);
    auto* data = addAttr(&req, IFLA_INFO_DATA, nullptr, 0);
    addAttr(&req, IFLA_RMNET_MUX_ID, &muxId, sizeof(muxId));
    /* The modem sends QMAP flow control commands in-band and waits for their
     * acknowledgement before it sends a flow's uplink again */
    struct ifla_rmnet_flags flags = {
            .flags = RMNET_FLAGS_INGRESS_DEAGGREGATION | RMNET_FLAGS_INGRESS_MAP_COMMANDS,
            .mask = RMNET_FLAGS_INGRESS_DEAGGREGATION | RMNET_FLAGS_INGRESS_MAP_COMMANDS |
                    RMNET_FLAGS_INGRESS_MAP_CKSUMV4 | RMNET_FLAGS_EGRESS_MAP_CKSUMV4,
    };
    /* QMAPv3 downlink carries a checksum trailer, QMAPv4 both directions */
    const auto proto = dlProtocol();
    if (proto == QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAPV3)
        flags.flags |= RMNET_FLAGS_INGRESS_MAP_CKSUMV4;
    if (proto == QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAPV4)
        flags.flags |= RMNET_FLAGS_INGRESS_MAP_CKSUMV4 | RMNET_FLAGS_EGRESS_MAP_CKSUMV4;
    addAttr(&req, IFLA_RMNET_FLAGS, &flags, sizeof(flags));
    endNest(&req, data);
    endNest(&req, linkinfo);

    if (send(fd, &req, req.nh.nlmsg_len, 0) < 0) {
        PLOG(ERROR) << "netlink send";
        return false;
    }
    char reply[1024];
    ssize_t n = recv(fd, reply, sizeof(reply), 0);
    if (n < 0) return false;
    auto* nh = reinterpret_cast<struct nlmsghdr*>(reply);
    if (nh->nlmsg_type == NLMSG_ERROR) {
        auto* e = static_cast<struct nlmsgerr*>(NLMSG_DATA(nh));
        if (e->error != 0) {
            LOG(ERROR) << "create " << name << ": " << strerror(-e->error);
            return false;
        }
    }
    LOG(INFO) << "created " << name << " on " << parent << " mux " << muxId;
    return true;
}

/* ---------------- QMI data path ---------------- */

int RadioData::muxId(int slot) const {
    return propInt("mux_id", 1) + sub() * kSlots + slot;
}

std::string RadioData::slotIfname(int slot) const {
    if (sub() == 0 && slot == 0) return prop("ifname", "rmnet_data0");
    return "rmnet_data" + std::to_string(sub() * kSlots + slot);
}

/*
 * The first slot uses the subscription's WDS client, the others get their
 * own, bound to the same subscription (an unbound one acts on the primary).
 */
QmiClientWds* RadioData::slotClient(int slot) {
    auto& s = mSlots[slot];
    if (slot == 0) s.wds = subWds();
    if (!s.wds) {
        auto& m = QmiModem::get();
        QmiClient* c = m.allocateExtra(QMI_SERVICE_WDS);
        if (c && !m.bindSubscription(c, sub())) {
            LOG(ERROR) << "extra WDS client not bound to subscription " << sub();
            m.release(&c);
        }
        s.wds = QMI_CLIENT_WDS(c);
        if (s.wds) watchSlot(slot);
    }
    return s.wds;
}

void RadioData::watchSlot(int slot) {
    auto& m = QmiModem::get();
    m.onIndication<QmiIndicationWdsPacketServiceStatusOutput>(
            QMI_CLIENT(mSlots[slot].wds), "packet-service-status",
            [this, slot](QmiIndicationWdsPacketServiceStatusOutput* o) {
                QmiWdsConnectionStatus status;
                gboolean reconfig;
                if (!qmi_indication_wds_packet_service_status_output_get_connection_status(
                            o, &status, &reconfig, nullptr))
                    return;
                /*
                 * A failed IPv4 attempt of an IPv4v6 setup is reported here
                 * too, after the IPv6 call is up: only drop calls of the
                 * family the indication is about.
                 */
                QmiWdsIpFamily family = QMI_WDS_IP_FAMILY_UNSPECIFIED;
                qmi_indication_wds_packet_service_status_output_get_ip_family(o, &family,
                                                                              nullptr);
                LOG(INFO) << "packet service status " << status << " family " << family
                          << " slot " << slot << " sub " << sub();
                if (status != QMI_WDS_CONNECTION_STATUS_DISCONNECTED) return;
                mExec.post([this, family, slot] {
                    std::vector<int32_t> cids;
                    {
                        std::lock_guard lk(mCallLock);
                        for (auto& [cid, c] : mCalls) {
                            if (c.slot != slot) continue;
                            if (family == QMI_WDS_IP_FAMILY_IPV4 && c.v6) continue;
                            if (family == QMI_WDS_IP_FAMILY_IPV6 && !c.v6) continue;
                            cids.push_back(cid);
                        }
                    }
                    for (int32_t cid : cids) dropCall(cid, false);
                    indicate()->dataCallListChanged(RadioIndicationType::UNSOLICITED,
                                                    getDataCallListBase());
                });
            });
}

void RadioData::setupIndications() {
    if (!subWds()) {
        LOG(ERROR) << "no WDS client for SIM slot " << sub() + 1 << ", mobile data unavailable";
        return;
    }
    mSlots[0].wds = subWds();
    watchSlot(0);
    QmiModem::get().onRawIndication(QMI_SERVICE_QOS,
                                    [this](QmiMessage* message) { onQosIndication(message); });
}

/* The data format is the port's, for both subscriptions: set it once. */
bool RadioData::prepareDataPath() {
    static std::mutex lock;
    static bool ready = false;
    std::lock_guard lk(lock);
    if (ready) return true;
    auto& m = QmiModem::get();
    const int epIface = propInt("ep_iface", 1);
    const bool qmap = propInt("qmap", 1) != 0;

    /* DPM: tell the modem which embedded endpoint carries data. QmiModem does
     * it together with DATA5_CNTL on modems behind the QMUX port; over QRTR
     * alone it is left to here. */
    if (!m.dpm && !m.dpmPortOpen) m.dpm = QMI_CLIENT_DPM(m.allocateExtra(QMI_SERVICE_DPM));
    if (m.dpm && !m.dpmPortOpen) {
        g_autoptr(GError) err = nullptr;
        auto* in = qmi_message_dpm_open_port_input_new();
        g_autoptr(GArray) hw =
                g_array_new(FALSE, FALSE, sizeof(QmiMessageDpmOpenPortInputHardwareDataPortsElement));
        QmiMessageDpmOpenPortInputHardwareDataPortsElement e{
                .endpoint_type = QMI_DATA_ENDPOINT_TYPE_EMBEDDED,
                .interface_number = static_cast<guint32>(epIface),
                .rx_endpoint_number = ipaModemRxEndpoint(),
                .tx_endpoint_number = ipaModemTxEndpoint(),
        };
        g_array_append_val(hw, e);
        qmi_message_dpm_open_port_input_set_hardware_data_ports(in, hw, nullptr);
        auto out = QMI_SYNC(dpm, open_port, m.dpm, in, &err);
        qmi_message_dpm_open_port_input_unref(in);
        if (!out) {
            LOG(WARNING) << "dpm open_port: " << err->message;
        } else {
            LOG(INFO) << "DPM data port: modem rx " << ipaModemRxEndpoint() << " tx "
                      << ipaModemTxEndpoint() << " (ep iface " << epIface << ")";
        }
    }

    /* WDA: raw IP, QMAP aggregation */
    if (m.wda) {
        g_autoptr(GError) err = nullptr;
        auto* in = qmi_message_wda_set_data_format_input_new();
        qmi_message_wda_set_data_format_input_set_endpoint_info(
                in, QMI_DATA_ENDPOINT_TYPE_EMBEDDED, epIface, nullptr);
        qmi_message_wda_set_data_format_input_set_link_layer_protocol(
                in, QMI_WDA_LINK_LAYER_PROTOCOL_RAW_IP, nullptr);
        /*
         * QMAP both ways, one datagram of at most 2048 bytes per transfer
         * (the IPA receive buffers are smaller than the modem's default
         * aggregate size). Checksum offload (QMAPv4) goes both ways or not
         * at all; QMAPv3 is a downlink format only.
         */
        auto dl = qmap ? dlProtocol() : QMI_WDA_DATA_AGGREGATION_PROTOCOL_DISABLED;
        auto ul = !qmap ? QMI_WDA_DATA_AGGREGATION_PROTOCOL_DISABLED
                  : dl == QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAPV4
                          ? QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAPV4
                          : QMI_WDA_DATA_AGGREGATION_PROTOCOL_QMAP;
        qmi_message_wda_set_data_format_input_set_uplink_data_aggregation_protocol(in, ul, nullptr);
        qmi_message_wda_set_data_format_input_set_downlink_data_aggregation_protocol(in, dl,
                                                                                      nullptr);
        if (qmap) {
            qmi_message_wda_set_data_format_input_set_downlink_data_aggregation_max_datagrams(
                    in, propInt("dl_datagrams", 1), nullptr);
            qmi_message_wda_set_data_format_input_set_downlink_data_aggregation_max_size(
                    in, propInt("dl_size", 2048), nullptr);
        }
        auto out = QMI_SYNC(wda, set_data_format, m.wda, in, &err);
        qmi_message_wda_set_data_format_input_unref(in);
        if (!out) {
            LOG(WARNING) << "wda set_data_format: " << err->message;
        } else {
            /* what the modem actually accepted (it may silently downgrade) */
            QmiWdaLinkLayerProtocol llp = QMI_WDA_LINK_LAYER_PROTOCOL_UNKNOWN;
            QmiWdaDataAggregationProtocol ul = QMI_WDA_DATA_AGGREGATION_PROTOCOL_DISABLED,
                                          dl = QMI_WDA_DATA_AGGREGATION_PROTOCOL_DISABLED;
            guint32 dlDg = 0, dlSz = 0;
            gboolean qos = FALSE;
            qmi_message_wda_set_data_format_output_get_link_layer_protocol(out.get(), &llp, nullptr);
            qmi_message_wda_set_data_format_output_get_uplink_data_aggregation_protocol(out.get(), &ul,
                                                                                        nullptr);
            qmi_message_wda_set_data_format_output_get_downlink_data_aggregation_protocol(out.get(), &dl,
                                                                                          nullptr);
            qmi_message_wda_set_data_format_output_get_downlink_data_aggregation_max_datagrams(
                    out.get(), &dlDg, nullptr);
            qmi_message_wda_set_data_format_output_get_downlink_data_aggregation_max_size(out.get(), &dlSz,
                                                                                          nullptr);
            qmi_message_wda_set_data_format_output_get_qos_format(out.get(), &qos, nullptr);
            LOG(INFO) << "wda data format accepted: link-layer " << llp << " ul-aggr " << ul
                      << " dl-aggr " << dl << " dl max " << dlDg << " dg / " << dlSz << " B, qos "
                      << int(qos) << " (ep iface " << epIface << ")";
        }
    }
    ready = true;
    return true;
}

/* WDS: bind a slot's client to its mux channel */
bool RadioData::bindSlot(int slot) {
    if (mSlots[slot].bound || !propInt("qmap", 1)) return true;
    QmiClientWds* wds = slotClient(slot);
    if (!wds) return false;
    const int epIface = propInt("ep_iface", 1);
    g_autoptr(GError) err = nullptr;
    auto* in = qmi_message_wds_bind_mux_data_port_input_new();
    qmi_message_wds_bind_mux_data_port_input_set_endpoint_info(
            in, QMI_DATA_ENDPOINT_TYPE_EMBEDDED, epIface, nullptr);
    qmi_message_wds_bind_mux_data_port_input_set_mux_id(in, muxId(slot), nullptr);
    /* The phone's own data call: only a tethering client is "tethered" */
    int clientType = propInt("client_type", -1);
    if (clientType >= 0)
        qmi_message_wds_bind_mux_data_port_input_set_client_type(
                in, static_cast<QmiWdsClientType>(clientType), nullptr);
    auto out = QMI_SYNC(wds, bind_mux_data_port, wds, in, &err);
    qmi_message_wds_bind_mux_data_port_input_unref(in);
    if (!out) {
        LOG(ERROR) << "wds bind_mux_data_port (mux " << muxId(slot) << "): " << err->message;
        return false;
    }
    LOG(INFO) << "wds (sub " << sub() << ") bound to mux " << muxId(slot) << " on ep iface "
              << epIface;
    mSlots[slot].bound = true;
    return true;
}

/*
 * Dedicated bearers (the network's QCI 1 bearer for IMS voice) are QoS flows
 * of the PDN. A QOS client bound to the slot's mux and the call's IP family
 * gets an event report for each, which goes to Telephony as a QosSession of
 * the call. This modem has the older QOS interface (no 0x002F), with nested
 * TLVs:
 *   0x002A SET CLIENT IP FAMILY PREF: TLV 0x01 u8 4/6
 *   0x002D BIND SUBSCRIPTION: TLV 0x01 u32
 *   0x0001 SET EVENT REPORT: TLV 0x10 global flow reporting (u8)
 *   0x0001 EVENT REPORT (indication): TLV 0x10 per flow, holding
 *     0x10 {u32 qos id, u8 new flow, u8 state: 1 activated, 2 modified,
 *           3 deleted, 4 suspended, 5 enabled, 6 disabled}
 *     0x11/0x12 TX/RX granted flow: 0x10 {0x12 {u32 max, u32 guaranteed} bit/s,
 *           0x1F u8 LTE QCI, ...}
 *     0x13/0x14 TX/RX filters: 0x10 per filter (see parseFilter)
 *     0x15 u8 flow type (1: network initiated)
 */
constexpr guint16 kQosSetEventReport = 0x0001;
constexpr guint16 kQosEventReportInd = 0x0001;
constexpr guint16 kQosSetIpFamilyPref = 0x002A;
constexpr guint16 kQosBindSubscription = 0x002D;

void RadioData::setupQos(int slot, bool v6) {
    auto& m = QmiModem::get();
    auto& s = mSlots[slot];
    if (s.qos) return; /* one family per slot: the first call's */
    s.qos = m.allocateExtra(QMI_SERVICE_QOS);
    if (!s.qos) {
        LOG(WARNING) << "no QOS client for slot " << slot;
        return;
    }
    g_autoptr(GError) err = nullptr;
    auto* in = qmi_message_qos_bind_mux_data_port_input_new();
    qmi_message_qos_bind_mux_data_port_input_set_endpoint(
            in, QMI_DATA_ENDPOINT_TYPE_EMBEDDED, propInt("ep_iface", 1), nullptr);
    qmi_message_qos_bind_mux_data_port_input_set_mux_id(in, muxId(slot), nullptr);
    QmiClientQos* qos = QMI_CLIENT_QOS(s.qos);
    auto out = QMI_SYNC(qos, bind_mux_data_port, qos, in, &err);
    qmi_message_qos_bind_mux_data_port_input_unref(in);
    if (!out) LOG(WARNING) << "qos bind_mux_data_port (mux " << muxId(slot) << "): " << err->message;
    g_clear_error(&err);
    if (QmiMessage* r = m.rawCommand(s.qos, kQosBindSubscription, {{0x01, {0xFF, 0, 0, 0}}}, &err))
        qmi_message_unref(r);
    g_clear_error(&err);
    QmiMessage* r = m.rawCommand(s.qos, kQosSetIpFamilyPref,
                                 {{0x01, {static_cast<uint8_t>(v6 ? 6 : 4)}}}, &err);
    if (!r) {
        LOG(WARNING) << "qos ip family: " << (err ? err->message : "failed");
        return;
    }
    qmi_message_unref(r);
    g_clear_error(&err);
    r = m.rawCommand(s.qos, kQosSetEventReport, {{0x10, {0x01}}}, &err);
    if (!r) {
        LOG(WARNING) << "qos event report: " << (err ? err->message : "failed");
        return;
    }
    qmi_message_unref(r);
    LOG(INFO) << "qos flows reported for mux " << muxId(slot) << (v6 ? " IPv6" : " IPv4")
              << " (cid " << int(qmi_client_get_cid(s.qos)) << ")";
}

static inline uint16_t le16(const guint8* p) { return p[0] | p[1] << 8; }
static inline uint32_t le32(const guint8* p) {
    return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
}

/* Walk nested TLVs (u8 type, u16 length, value) of a buffer. */
template <typename Fn>
static void forEachTlv(const guint8* p, size_t len, Fn fn) {
    while (len >= 3) {
        size_t l = le16(p + 1);
        if (l + 3 > len) break;
        fn(p[0], p + 3, l);
        p += l + 3;
        len -= l + 3;
    }
}

/*
 * One filter spec: 0x11 u8 IP version, 0x12/0x13 IPv4 src/dst {u32 addr,
 * u32 mask}, 0x14 u8 protocol (6, 17, 0xFD both), 0x16/0x17 IPv6 src/dst
 * {16 bytes, u8 prefix}, 0x1B-0x1E TCP/UDP src/dst ports and 0x24/0x25
 * transport src/dst ports {u16 start, u16 range}, 0x22 u8 precedence.
 * TX filters match uplink packets (source = us), RX filters downlink ones.
 */
static aidl::QosFilter parseFilter(const guint8* p, size_t len, bool tx) {
    aidl::QosFilter f{};
    f.direction = tx ? aidl::QosFilter::DIRECTION_UPLINK : aidl::QosFilter::DIRECTION_DOWNLINK;
    f.protocol = aidl::QosFilter::PROTOCOL_UNSPECIFIED;
    f.tos.set<aidl::QosFilterTypeOfService::noinit>(true);
    f.flowLabel.set<aidl::QosFilterIpv6FlowLabel::noinit>(true);
    f.spi.set<aidl::QosFilterIpsecSpi::noinit>(true);
    std::vector<std::string> src, dst;
    std::optional<aidl::PortRange> srcPort, dstPort;
    char buf[INET6_ADDRSTRLEN];
    forEachTlv(p, len, [&](guint8 t, const guint8* v, size_t l) {
        switch (t) {
            case 0x12:
            case 0x13:
                if (l >= 8) {
                    uint32_t mask = le32(v + 4);
                    (t == 0x12 ? src : dst)
                            .push_back(ipv4ToString(le32(v)) + "/" +
                                       std::to_string(mask ? __builtin_popcount(mask) : 32));
                }
                break;
            case 0x14:
                if (l >= 1 && (v[0] == 6 || v[0] == 17)) f.protocol = static_cast<int8_t>(v[0]);
                break;
            case 0x16:
            case 0x17:
                if (l >= 17 && inet_ntop(AF_INET6, v, buf, sizeof(buf)))
                    (t == 0x16 ? src : dst)
                            .push_back(std::string(buf) + "/" + std::to_string(v[16] ? v[16] : 128));
                break;
            case 0x1B: case 0x1D: case 0x24:
            case 0x1C: case 0x1E: case 0x25:
                if (l >= 4) {
                    aidl::PortRange range{le16(v), le16(v) + le16(v + 2)};
                    (t == 0x1B || t == 0x1D || t == 0x24 ? srcPort : dstPort) = range;
                    if (t <= 0x1C) f.protocol = aidl::QosFilter::PROTOCOL_TCP;
                    else if (t <= 0x1E) f.protocol = aidl::QosFilter::PROTOCOL_UDP;
                }
                break;
            case 0x22:
                if (l >= 1) f.precedence = v[0];
                break;
        }
    });
    f.localAddresses = tx ? src : dst;
    f.remoteAddresses = tx ? dst : src;
    f.localPort = tx ? srcPort : dstPort;
    f.remotePort = tx ? dstPort : srcPort;
    return f;
}

struct QosFlowEvent {
    guint32 id = 0;
    int state = 0;
    bool haveSpec = false;
    aidl::QosSession session;
};

static QosFlowEvent parseFlow(const guint8* p, size_t len) {
    QosFlowEvent ev;
    aidl::EpsQos eps{};
    ev.session.qosSessionId = 0;
    forEachTlv(p, len, [&](guint8 t, const guint8* v, size_t l) {
        if (t == 0x10 && l >= 6) {
            ev.id = le32(v);
            ev.state = v[5];
        } else if ((t == 0x11 || t == 0x12) && l >= 3) {
            ev.haveSpec = true;
            forEachTlv(v, l, [&](guint8, const guint8* spec, size_t sl) {
                forEachTlv(spec, sl, [&](guint8 pt, const guint8* pv, size_t pl) {
                    if (pt == 0x12 && pl >= 8) {
                        aidl::QosBandwidth bw{static_cast<int32_t>(le32(pv) / 1000),
                                              static_cast<int32_t>(le32(pv + 4) / 1000)};
                        (t == 0x11 ? eps.uplink : eps.downlink) = bw;
                    } else if (pt == 0x1F && pl >= 1 && pv[0]) {
                        eps.qci = pv[0];
                    }
                });
            });
        } else if (t == 0x13 || t == 0x14) {
            ev.haveSpec = true;
            forEachTlv(v, l, [&](guint8, const guint8* fv, size_t fl) {
                ev.session.qosFilters.push_back(parseFilter(fv, fl, t == 0x13));
            });
        }
    });
    ev.session.qosSessionId = static_cast<int32_t>(ev.id);
    ev.session.qos.set<aidl::Qos::eps>(eps);
    return ev;
}

void RadioData::onQosIndication(QmiMessage* message) {
    if (qmi_message_get_message_id(message) != kQosEventReportInd) return;
    guint8 cid = qmi_message_get_client_id(message);
    int slot = -1;
    for (int i = 0; i < kSlots; i++)
        if (mSlots[i].qos && qmi_client_get_cid(mSlots[i].qos) == cid) slot = i;
    std::vector<QosFlowEvent> events;
    struct Ctx {
        std::vector<QosFlowEvent>* events;
    } ctx{&events};
    qmi_message_foreach_raw_tlv(
            message,
            [](guint8 type, const guint8* value, gsize length, gpointer ud) {
                if (type == 0x10)
                    static_cast<Ctx*>(ud)->events->push_back(parseFlow(value, length));
            },
            &ctx);
    /* every RadioData sees every QOS indication: the other SIM slot's are not ours */
    if (slot < 0) {
        return;
    }
    for (auto& ev : events) {
        const auto& eps = ev.session.qos.get<aidl::Qos::eps>();
        LOG(INFO) << "qos flow " << ev.id << " state " << ev.state << " on slot " << slot
                  << ": qci " << eps.qci << ", ul " << eps.uplink.guaranteedBitrateKbps << "/"
                  << eps.uplink.maxBitrateKbps << " dl " << eps.downlink.guaranteedBitrateKbps
                  << "/" << eps.downlink.maxBitrateKbps << " kbps, "
                  << ev.session.qosFilters.size() << " filters";
        for (const auto& f : ev.session.qosFilters) LOG(INFO) << "  " << f.toString();
    }
    mExec.post([this, slot, events] {
        auto& flows = mSlots[slot].flows;
        for (const auto& ev : events) {
            if (ev.state == 3 /* deleted */) {
                flows.erase(ev.id);
            } else if (ev.state == 4 || ev.state == 6 /* suspended, disabled */) {
                continue;
            } else if (ev.haveSpec) {
                /*
                 * Only dedicated bearers: they always come with a TFT. A
                 * change without specs keeps what is known.
                 */
                if (ev.session.qosFilters.empty()) flows.erase(ev.id);
                else flows[ev.id] = ev.session;
            }
        }
        publishQos(slot);
    });
}

void RadioData::publishQos(int slot) {
    std::vector<aidl::SetupDataCallResult> changed;
    {
        std::lock_guard lk(mCallLock);
        for (auto& [cid, c] : mCalls) {
            if (c.slot != slot) continue;
            c.result.qosSessions.clear();
            for (const auto& [id, f] : mSlots[slot].flows) c.result.qosSessions.push_back(f);
            changed.push_back(c.result);
        }
    }
    for (auto& r : changed) setupDataCallBase(r);
}

static int prefixFromMask(uint32_t mask) {
    return mask ? __builtin_popcount(mask) : 32;
}

static QmiWdsPdpType pdpType(aidl::PdpProtocolType p) {
    switch (p) {
        case aidl::PdpProtocolType::IP:
            return QMI_WDS_PDP_TYPE_IPV4;
        case aidl::PdpProtocolType::IPV6:
            return QMI_WDS_PDP_TYPE_IPV6;
        default:
            return QMI_WDS_PDP_TYPE_IPV4_OR_IPV6;
    }
}

/*
 * The IMS PDN has to ask the network for P-CSCF addresses (PCO) and carry the
 * IM CN subsystem flag. Both are modem profile settings, not start network
 * parameters, so the call is started from a 3GPP profile for its APN: an
 * existing one, updated, or a new one.
 */
int RadioData::imsProfileIndex(const aidl::DataProfileInfo& profile) {
    QmiClientWds* wds = subWds();
    g_autoptr(GError) err = nullptr;
    int index = -1;
    auto* lin = qmi_message_wds_get_profile_list_input_new();
    qmi_message_wds_get_profile_list_input_set_profile_type(lin, QMI_WDS_PROFILE_TYPE_3GPP, nullptr);
    auto list = QMI_SYNC(wds, get_profile_list, wds, lin, &err);
    qmi_message_wds_get_profile_list_input_unref(lin);
    GArray* profiles = nullptr;
    if (list) qmi_message_wds_get_profile_list_output_get_profile_list(list.get(), &profiles, nullptr);
    for (guint i = 0; profiles && i < profiles->len && index < 0; i++) {
        auto& p = g_array_index(profiles, QmiMessageWdsGetProfileListOutputProfileListProfile, i);
        g_clear_error(&err);
        auto* sin = qmi_message_wds_get_profile_settings_input_new();
        qmi_message_wds_get_profile_settings_input_set_profile_id(sin, QMI_WDS_PROFILE_TYPE_3GPP,
                                                                  p.profile_index, nullptr);
        auto s = QMI_SYNC(wds, get_profile_settings, wds, sin, &err);
        qmi_message_wds_get_profile_settings_input_unref(sin);
        const gchar* apn = nullptr;
        if (s && qmi_message_wds_get_profile_settings_output_get_apn_name(s.get(), &apn, nullptr) &&
            apn && strcasecmp(apn, profile.apn.c_str()) == 0)
            index = p.profile_index;
    }
    g_clear_error(&err);
    if (index >= 0) {
        auto* in = qmi_message_wds_modify_profile_input_new();
        qmi_message_wds_modify_profile_input_set_profile_identifier(in, QMI_WDS_PROFILE_TYPE_3GPP,
                                                                    index, nullptr);
        qmi_message_wds_modify_profile_input_set_pdp_type(in, pdpType(profile.protocol), nullptr);
        qmi_message_wds_modify_profile_input_set_pcscf_address_using_pco(in, TRUE, nullptr);
        qmi_message_wds_modify_profile_input_set_imcn_flag(in, TRUE, nullptr);
        auto out = QMI_SYNC(wds, modify_profile, wds, in, &err);
        qmi_message_wds_modify_profile_input_unref(in);
        if (!out) LOG(WARNING) << "modify IMS profile " << index << ": " << err->message;
    } else {
        auto* in = qmi_message_wds_create_profile_input_new();
        qmi_message_wds_create_profile_input_set_profile_type(in, QMI_WDS_PROFILE_TYPE_3GPP, nullptr);
        qmi_message_wds_create_profile_input_set_apn_name(in, profile.apn.c_str(), nullptr);
        qmi_message_wds_create_profile_input_set_pdp_type(in, pdpType(profile.protocol), nullptr);
        qmi_message_wds_create_profile_input_set_pcscf_address_using_pco(in, TRUE, nullptr);
        qmi_message_wds_create_profile_input_set_imcn_flag(in, TRUE, nullptr);
        auto out = QMI_SYNC(wds, create_profile, wds, in, &err);
        qmi_message_wds_create_profile_input_unref(in);
        guint8 idx = 0;
        if (out && qmi_message_wds_create_profile_output_get_profile_identifier(out.get(), nullptr,
                                                                                &idx, nullptr))
            index = idx;
        else
            LOG(ERROR) << "create IMS profile: " << (err ? err->message : "no index");
    }
    LOG(INFO) << "IMS profile for " << profile.apn << ": " << index;
    return index;
}

/*
 * The APN name with the operator identifier of this SIM's home network
 * (3GPP TS 23.003, 9.1), empty if there is none to add.
 */
std::string RadioData::fullApnName(const std::string& apn) {
    QmiClientNas* nas = QmiModem::get().sub(sub()).nas;
    if (!nas || apn.empty() || EndsWithIgnoreCase(apn, ".gprs")) return "";
    g_autoptr(GError) err = nullptr;
    auto out = QMI_SYNC(nas, get_home_network, nas, nullptr, &err);
    guint16 mcc = 0, mnc = 0;
    if (!out || !qmi_message_nas_get_home_network_output_get_home_network(out.get(), &mcc, &mnc,
                                                                          nullptr, &err)) {
        LOG(WARNING) << "nas get_home_network: " << err->message;
        return "";
    }
    return StringPrintf("%s.mnc%03u.mcc%03u.gprs", apn.c_str(), mnc, mcc);
}

/*
 * P-CSCF addresses of a call: GET RUNTIME SETTINGS asked for the P-CSCF
 * server lists directly, since libqmi only decodes the IPv4 one. TLV 0x23
 * holds IPv4 addresses, 0x2E IPv6 ones (count byte, then the addresses).
 */
std::vector<std::string> RadioData::pcscfAddresses(QmiClientWds* wds) {
    constexpr guint16 kGetRuntimeSettings = 0x002D;
    constexpr uint32_t kPcscfServerList = 1u << 11;
    std::vector<uint8_t> mask{kPcscfServerList & 0xff, (kPcscfServerList >> 8) & 0xff,
                              (kPcscfServerList >> 16) & 0xff, kPcscfServerList >> 24};
    g_autoptr(GError) err = nullptr;
    QmiMessage* resp = QmiModem::get().rawCommand(QMI_CLIENT(wds), kGetRuntimeSettings,
                                                  {{0x10, mask}}, &err);
    std::vector<std::string> out;
    if (!resp) {
        LOG(WARNING) << "runtime settings (P-CSCF): " << (err ? err->message : "failed");
        return out;
    }
    guint16 len = 0;
    if (const guint8* v4 = qmi_message_get_raw_tlv(resp, 0x23, &len); v4 && len >= 1) {
        for (int i = 0; i < v4[0] && 1 + (i + 1) * 4 <= len; i++) {
            const guint8* a = v4 + 1 + i * 4;
            /* little endian, like the other QMI IPv4 addresses */
            out.push_back(ipv4ToString(a[0] | a[1] << 8 | a[2] << 16 | uint32_t(a[3]) << 24));
        }
    }
    if (const guint8* v6 = qmi_message_get_raw_tlv(resp, 0x2E, &len); v6 && len >= 1) {
        for (int i = 0; i < v6[0] && 1 + (i + 1) * 16 <= len; i++) {
            char buf[INET6_ADDRSTRLEN];
            if (inet_ntop(AF_INET6, v6 + 1 + i * 16, buf, sizeof(buf))) out.push_back(buf);
        }
    }
    qmi_message_unref(resp);
    return out;
}

bool RadioData::startNetwork(int slot, const aidl::DataProfileInfo& profile, QmiWdsIpFamily family,
                             int profileIndex, guint32* handlep) {
    auto& m = QmiModem::get();
    QmiClientWds* wds = mSlots[slot].wds;
    g_autoptr(GError) err = nullptr;
    auto* fam = qmi_message_wds_set_ip_family_input_new();
    qmi_message_wds_set_ip_family_input_set_preference(fam, family, nullptr);
    auto famOut = QMI_SYNC(wds, set_ip_family, wds, fam, &err);
    qmi_message_wds_set_ip_family_input_unref(fam);
    if (!famOut) LOG(WARNING) << "wds set_ip_family: " << err->message;
    g_clear_error(&err);

    auto* in = qmi_message_wds_start_network_input_new();
    if (profileIndex >= 0)
        qmi_message_wds_start_network_input_set_profile_index_3gpp(in, profileIndex, nullptr);
    else
        qmi_message_wds_start_network_input_set_apn(in, profile.apn.c_str(), nullptr);
    qmi_message_wds_start_network_input_set_ip_family_preference(in, family, nullptr);
    int auth = QMI_WDS_AUTHENTICATION_NONE;
    if (profile.authType == aidl::ApnAuthType::PAP_NO_CHAP ||
        profile.authType == aidl::ApnAuthType::PAP_CHAP)
        auth |= QMI_WDS_AUTHENTICATION_PAP;
    if (profile.authType == aidl::ApnAuthType::NO_PAP_CHAP ||
        profile.authType == aidl::ApnAuthType::PAP_CHAP)
        auth |= QMI_WDS_AUTHENTICATION_CHAP;
    qmi_message_wds_start_network_input_set_authentication_preference(
            in, static_cast<QmiWdsAuthentication>(auth), nullptr);
    if (!profile.user.empty())
        qmi_message_wds_start_network_input_set_username(in, profile.user.c_str(), nullptr);
    if (!profile.password.empty())
        qmi_message_wds_start_network_input_set_password(in, profile.password.c_str(), nullptr);

    GAsyncResult* res = m.call(
            [&](GAsyncReadyCallback cb, gpointer ud) {
                qmi_client_wds_start_network(wds, in, 60, nullptr, cb, ud);
            },
            70000);
    qmi_message_wds_start_network_input_unref(in);
    QmiMessageWdsStartNetworkOutput* out =
            res ? qmi_client_wds_start_network_finish(wds, res, &err) : nullptr;
    if (res) g_object_unref(res);
    guint32 handle = 0;
    bool started = out && qmi_message_wds_start_network_output_get_result(out, &err) &&
                   qmi_message_wds_start_network_output_get_packet_data_handle(out, &handle,
                                                                               nullptr);
    if (!started) {
        QmiWdsCallEndReason reason = QMI_WDS_CALL_END_REASON_GENERIC_UNSPECIFIED;
        QmiWdsVerboseCallEndReasonType vtype = QmiWdsVerboseCallEndReasonType(0);
        gint16 vreason = 0;
        if (out) {
            qmi_message_wds_start_network_output_get_call_end_reason(out, &reason, nullptr);
            qmi_message_wds_start_network_output_get_verbose_call_end_reason(out, &vtype,
                                                                             &vreason, nullptr);
            qmi_message_wds_start_network_output_unref(out);
        }
        LOG(ERROR) << "start_network: " << (err ? err->message : "timeout") << " (reason "
                   << reason << ", verbose " << vtype << "/" << vreason << ")";
        mLastEndVerbose = vreason;
        return false;
    }
    qmi_message_wds_start_network_output_unref(out);
    *handlep = handle;
    return true;
}

void RadioData::doSetup(int32_t serial, aidl::DataProfileInfo profile) {
    auto fail = [&](aidl::DataCallFailCause cause, const char* why) {
        LOG(ERROR) << "setupDataCall " << profile.apn << ": " << why;
        aidl::SetupDataCallResult r{};
        r.cause = cause;
        r.suggestedRetryTime = 5000;
        r.cid = -1;
        r.active = aidl::SetupDataCallResult::DATA_CONNECTION_STATUS_INACTIVE;
        respond()->setupDataCallResponse(noError(serial), r);
    };
    if (!subWds()) return fail(aidl::DataCallFailCause::ERROR_UNSPECIFIED, "no WDS");
    if (!prepareDataPath()) return fail(aidl::DataCallFailCause::ERROR_UNSPECIFIED, "data path");

    int slot = -1;
    {
        std::lock_guard lk(mCallLock);
        for (int s = 0; s < kSlots && slot < 0; s++) {
            bool used = false;
            for (auto& [cid, c] : mCalls) used |= c.slot == s;
            if (!used) slot = s;
        }
    }
    if (slot < 0) return fail(aidl::DataCallFailCause::INSUFFICIENT_RESOURCES, "no free slot");
    if (!bindSlot(slot)) return fail(aidl::DataCallFailCause::ERROR_UNSPECIFIED, "mux bind");
    QmiClientWds* wds = mSlots[slot].wds;

    const bool ims = profile.supportedApnTypesBitmap & static_cast<int32_t>(aidl::ApnTypes::IMS);
    /* What is asked for: the profile, with the full APN name if need be */
    aidl::DataProfileInfo request = profile;
    int profileIndex = ims ? imsProfileIndex(request) : -1;

    g_autoptr(GError) err = nullptr;
    /*
     * IPv4v6 profiles: IPv4 first, IPv6 when the network only grants an
     * IPv6 PDN (e.g. the LTE default bearer).
     */
    QmiWdsIpFamily family = profile.protocol == aidl::PdpProtocolType::IPV6
                                    ? QMI_WDS_IP_FAMILY_IPV6
                                    : QMI_WDS_IP_FAMILY_IPV4;
    const bool canFallBack = profile.protocol == aidl::PdpProtocolType::IPV4V6;
    guint32 handle = 0;
    for (;;) {
        if (startNetwork(slot, request, family, profileIndex, &handle)) break;
        /* 208: the modem's "IPv4 call disallowed"; 51: ESM cause "PDN type IPv6 only allowed" */
        if (canFallBack && family == QMI_WDS_IP_FAMILY_IPV4 &&
            (mLastEndVerbose == 208 || mLastEndVerbose == 51)) {
            LOG(INFO) << "setupDataCall " << profile.apn << ": no IPv4, trying IPv6";
            family = QMI_WDS_IP_FAMILY_IPV6;
            continue;
        }
        /*
         * 236, "call already present": the modem takes one call of an APN
         * name, ignoring case, across both SIMs, and both carriers may well
         * use "ims". The full name is the same APN to the network and
         * another one to the modem.
         */
        if (mLastEndVerbose == 236 && request.apn == profile.apn) {
            const std::string full = fullApnName(profile.apn);
            if (!full.empty()) {
                LOG(INFO) << "setupDataCall " << profile.apn << ": name in use, trying " << full;
                request.apn = full;
                if (ims) profileIndex = imsProfileIndex(request);
                continue;
            }
        }
        return fail(aidl::DataCallFailCause::ERROR_UNSPECIFIED, "start_network");
    }
    const bool v6 = family == QMI_WDS_IP_FAMILY_IPV6;
    LOG(INFO) << "start_network " << request.apn << (v6 ? " (IPv6)" : " (IPv4)") << " slot "
              << slot << ": handle " << handle;

    g_clear_error(&err);
    auto* sin = qmi_message_wds_get_current_settings_input_new();
    qmi_message_wds_get_current_settings_input_set_requested_settings(
            sin,
            static_cast<QmiWdsRequestedSettings>(
                    QMI_WDS_REQUESTED_SETTINGS_IP_ADDRESS | QMI_WDS_REQUESTED_SETTINGS_GATEWAY_INFO |
                    QMI_WDS_REQUESTED_SETTINGS_DNS_ADDRESS | QMI_WDS_REQUESTED_SETTINGS_MTU |
                    QMI_WDS_REQUESTED_SETTINGS_IP_FAMILY),
            nullptr);
    auto settings = QMI_SYNC(wds, get_current_settings, wds, sin, &err);
    qmi_message_wds_get_current_settings_input_unref(sin);
    if (!settings) {
        LOG(ERROR) << "get_current_settings: " << err->message;
        return fail(aidl::DataCallFailCause::ERROR_UNSPECIFIED, "settings");
    }
    guint32 ip = 0, gw = 0, mask = 0, dns1 = 0, dns2 = 0, mtu = 0;
    qmi_message_wds_get_current_settings_output_get_ipv4_address(settings.get(), &ip, nullptr);
    qmi_message_wds_get_current_settings_output_get_ipv4_gateway_address(settings.get(), &gw,
                                                                          nullptr);
    qmi_message_wds_get_current_settings_output_get_ipv4_gateway_subnet_mask(settings.get(), &mask,
                                                                              nullptr);
    qmi_message_wds_get_current_settings_output_get_primary_ipv4_dns_address(settings.get(), &dns1,
                                                                              nullptr);
    qmi_message_wds_get_current_settings_output_get_secondary_ipv4_dns_address(settings.get(),
                                                                                &dns2, nullptr);
    qmi_message_wds_get_current_settings_output_get_mtu(settings.get(), &mtu, nullptr);
    GArray *ip6 = nullptr, *gw6 = nullptr, *dns6a = nullptr, *dns6b = nullptr;
    guint8 prefix6 = 0, gwPrefix6 = 0;
    if (v6) {
        qmi_message_wds_get_current_settings_output_get_ipv6_address(settings.get(), &ip6,
                                                                     &prefix6, nullptr);
        qmi_message_wds_get_current_settings_output_get_ipv6_gateway_address(
                settings.get(), &gw6, &gwPrefix6, nullptr);
        qmi_message_wds_get_current_settings_output_get_ipv6_primary_dns_address(settings.get(),
                                                                                 &dns6a, nullptr);
        qmi_message_wds_get_current_settings_output_get_ipv6_secondary_dns_address(
                settings.get(), &dns6b, nullptr);
    }
    std::vector<std::string> pcscf;
    if (ims) pcscf = pcscfAddresses(wds);

    /* Linux side: rmnet mux device on top of the IPA netdev */
    std::string ipaIf = prop("ipa_iface", "rmnet_ipa0");
    std::string ifname = slotIfname(slot);
    if (propInt("qmap", 1)) {
        setIfUp(ipaIf, true);
        if (!createRmnet(ipaIf, ifname, muxId(slot)))
            LOG(ERROR) << "rmnet link setup failed, data will not flow";
    } else {
        ifname = ipaIf;
    }
    /* rmnet MTU is capped at parent MTU - MAP header (IPA: 1500 - 4); never
     * report more than the link really takes, netd's set-MTU would fail */
    int linkMtu = getIfMtu(ifname);
    if (mtu == 0 || mtu >= 65536) mtu = linkMtu;
    if (linkMtu > 0 && static_cast<int>(mtu) > linkMtu) mtu = linkMtu;
    setIfUp(ifname, true, static_cast<int>(mtu) != linkMtu ? mtu : 0);
    const int prefix = v6 ? prefix6 : prefixFromMask(mask);
    std::array<uint8_t, 16> ip6Raw{};
    if (v6 && ip6 && ip6->len >= 8) {
        for (int i = 0; i < 8; i++) {
            uint16_t w = g_array_index(ip6, guint16, i);
            ip6Raw[i * 2] = w >> 8;
            ip6Raw[i * 2 + 1] = w & 0xff;
        }
    }
    if (v6 && !ifAddr6(ifname, ip6Raw, prefix, true))
        LOG(ERROR) << "could not configure the IPv6 address on " << ifname;
    if (!v6 && !ifAddr(ifname, ip, prefix, true))
        LOG(ERROR) << "could not configure " << ipv4ToString(ip) << " on " << ifname;

    aidl::SetupDataCallResult r{};
    r.cause = aidl::DataCallFailCause::NONE;
    r.suggestedRetryTime = RadioConst::VALUE_UNAVAILABLE_LONG;
    r.cid = setupDataCallCid();
    r.active = aidl::SetupDataCallResult::DATA_CONNECTION_STATUS_ACTIVE;
    r.type = v6 ? aidl::PdpProtocolType::IPV6 : aidl::PdpProtocolType::IP;
    r.ifname = ifname;
    r.addresses = {{
            .address = (v6 ? ipv6ToString(ip6) : ipv4ToString(ip)) + "/" + std::to_string(prefix),
            .addressProperties = 0,
            .deprecationTime = RadioConst::VALUE_UNAVAILABLE_LONG,
            .expirationTime = RadioConst::VALUE_UNAVAILABLE_LONG,
    }};
    if (v6) {
        if (dns6a) r.dnses.push_back(ipv6ToString(dns6a));
        if (dns6b) r.dnses.push_back(ipv6ToString(dns6b));
        if (gw6) r.gateways.push_back(ipv6ToString(gw6));
    } else {
        if (dns1) r.dnses.push_back(ipv4ToString(dns1));
        if (dns2) r.dnses.push_back(ipv4ToString(dns2));
        if (gw) r.gateways.push_back(ipv4ToString(gw));
    }
    r.pcscf = pcscf;
    r.mtuV4 = !v6 && mtu > 0 && mtu < 65536 ? mtu : 0;
    r.mtuV6 = v6 && mtu > 0 && mtu < 65536 ? mtu : 0;
    r.handoverFailureMode = aidl::SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY;
    r.pduSessionId = 0;
    LOG(INFO) << "data call up: " << ifname << (v6 ? " IPv6" : " IPv4") << " mtu " << mtu
              << (ims ? " (IMS, " + std::to_string(pcscf.size()) + " P-CSCF)" : "");
    {
        std::lock_guard lk(mCallLock);
        if (!mSlots[slot].flows.empty())
            for (const auto& [id, f] : mSlots[slot].flows) r.qosSessions.push_back(f);
        mCalls[r.cid] = {slot, handle, v6, {ifname, v6 ? 0 : ip, prefix, v6, ip6Raw}, r};
    }
    setupDataCallBase(r);
    respond()->setupDataCallResponse(noError(serial), r);
    setupQos(slot, v6);
}

ScopedAStatus RadioData::setupDataCall(int32_t serial, AccessNetwork accessNetwork,
                                       const aidl::DataProfileInfo& dataProfileInfo,
                                       bool roamingAllowed, aidl::DataRequestReason reason,
                                       const std::vector<aidl::LinkAddress>&,
                                       const std::vector<std::string>&, int32_t,
                                       const std::optional<aidl::SliceInfo>&, bool) {
    LOG_CALL << static_cast<int>(accessNetwork) << " " << dataProfileInfo.apn << " "
             << roamingAllowed << " " << static_cast<int>(reason);
    mExec.post([this, serial, dataProfileInfo] { doSetup(serial, dataProfileInfo); });
    return ok();
}

void RadioData::dropCall(int32_t cid, bool stopNetwork) {
    Call call;
    {
        std::lock_guard lk(mCallLock);
        auto it = mCalls.find(cid);
        if (it == mCalls.end()) return;
        call = it->second;
        mCalls.erase(it);
        bool slotUsed = false;
        for (auto& [id, c] : mCalls) slotUsed |= c.slot == call.slot;
        if (!slotUsed) mSlots[call.slot].flows.clear();
    }
    const IfAddr& addr = call.addr;
    if (!addr.ifname.empty() && addr.v6) ifAddr6(addr.ifname, addr.ip6, addr.prefix, false);
    else if (!addr.ifname.empty() && addr.ip) ifAddr(addr.ifname, addr.ip, addr.prefix, false);
    if (stopNetwork) {
        QmiClientWds* wds = mSlots[call.slot].wds;
        g_autoptr(GError) err = nullptr;
        auto* in = qmi_message_wds_stop_network_input_new();
        qmi_message_wds_stop_network_input_set_packet_data_handle(in, call.handle, nullptr);
        auto out = QMI_SYNC(wds, stop_network, wds, in, &err);
        qmi_message_wds_stop_network_input_unref(in);
        if (!out) LOG(WARNING) << "stop_network: " << err->message;
    }
    deactivateDataCallBase(cid);
}

ScopedAStatus RadioData::deactivateDataCall(int32_t serial, int32_t cid,
                                            aidl::DataRequestReason reason) {
    LOG_CALL << cid << " " << static_cast<int>(reason);
    mExec.post([this, serial, cid] {
        dropCall(cid, true);
        respond()->deactivateDataCallResponse(noError(serial));
    });
    return ok();
}

/*
 * Handover of a PDN between LTE and Wi-Fi (the ePDG tunnel is the AP's,
 * through IWLAN): nothing to prepare in the modem. Telephony brings the
 * tunnel up and then deactivates the LTE call with reason HANDOVER, or sets
 * the LTE call up again on the way back.
 */
ScopedAStatus RadioData::startHandover(int32_t serial, int32_t callId) {
    LOG_CALL << callId;
    respond()->startHandoverResponse(noError(serial));
    return ok();
}

ScopedAStatus RadioData::cancelHandover(int32_t serial, int32_t callId) {
    LOG_CALL << callId;
    respond()->cancelHandoverResponse(noError(serial));
    return ok();
}

/*
 * PDU session ids (1-15, TS 24.007): Telephony asks for one before every
 * IWLAN data call, for a later handover to 5G. LTE has no use for them, so
 * they are only handed out and taken back.
 */
ScopedAStatus RadioData::allocatePduSessionId(int32_t serial) {
    LOG_CALL;
    int32_t id = 0;
    {
        std::lock_guard lk(mCallLock);
        for (int i = 0; i < 15 && !id; i++) {
            if (!(mPduSessionIds & (1u << i))) {
                mPduSessionIds |= 1u << i;
                id = i + 1;
            }
        }
    }
    if (id)
        respond()->allocatePduSessionIdResponse(noError(serial), id);
    else
        respond()->allocatePduSessionIdResponse(errorResponse(serial, RadioError::NO_RESOURCES), 0);
    return ok();
}

ScopedAStatus RadioData::releasePduSessionId(int32_t serial, int32_t id) {
    LOG_CALL << id;
    {
        std::lock_guard lk(mCallLock);
        if (id >= 1 && id <= 15) mPduSessionIds &= ~(1u << (id - 1));
    }
    respond()->releasePduSessionIdResponse(noError(serial));
    return ok();
}

}  // namespace oneplus2::radio
