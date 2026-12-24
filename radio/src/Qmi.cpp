/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "qmiril"

#include "Qmi.h"

#include <arpa/inet.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include <android-base/file.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>

#include <android-base/logging.h>

namespace oneplus2::radio {

using namespace std::chrono_literals;

/* ---------------- SerialExecutor ---------------- */

SerialExecutor::SerialExecutor(std::string name)
    : mName(std::move(name)), mThread([this] { loop(); }) {}

SerialExecutor::~SerialExecutor() {
    {
        std::lock_guard lk(mLock);
        mStop = true;
    }
    mCond.notify_all();
    if (mThread.joinable()) mThread.join();
}

void SerialExecutor::post(std::function<void()> job) {
    {
        std::lock_guard lk(mLock);
        mJobs.push_back(std::move(job));
    }
    mCond.notify_one();
}

void SerialExecutor::loop() {
    pthread_setname_np(pthread_self(), mName.substr(0, 15).c_str());
    while (true) {
        std::function<void()> job;
        {
            std::unique_lock lk(mLock);
            mCond.wait(lk, [this] { return mStop || !mJobs.empty(); });
            if (mStop && mJobs.empty()) return;
            job = std::move(mJobs.front());
            mJobs.pop_front();
        }
        job();
    }
}

/* ---------------- QmiModem ---------------- */

QmiModem& QmiModem::get() {
    static QmiModem instance;
    return instance;
}

static thread_local bool tOnGlibThread = false;

void QmiModem::glibThread() {
    pthread_setname_np(pthread_self(), "qmi-glib");
    tOnGlibThread = true;
    g_main_context_push_thread_default(mContext);
    g_main_loop_run(mLoop);
    LOG(FATAL) << "GLib main loop exited";
}

void QmiModem::start() {
    mContext = g_main_context_new();
    mLoop = g_main_loop_new(mContext, FALSE);
    mGlibThread = std::thread([this] { glibThread(); });

    mConnectThread = std::thread([this] {
        pthread_setname_np(pthread_self(), "qmi-connect");
        for (int attempt = 1;; attempt++) {
            if (connectOnce()) break;
            LOG(WARNING) << "QMI connect attempt " << attempt << " failed, retrying";
            std::this_thread::sleep_for(attempt < 20 ? 3s : 10s);
        }
        LOG(INFO) << "QMI modem ready";
        mReady = true;
        std::vector<std::function<void()>> cbs;
        {
            std::lock_guard lk(mReadyLock);
            cbs = mReadyCallbacks;
        }
        for (auto& cb : cbs) cb();
    });
}

void QmiModem::onReady(std::function<void()> cb) {
    std::lock_guard lk(mReadyLock);
    mReadyCallbacks.push_back(std::move(cb));
}

void QmiModem::runOnLoop(std::function<void()> fn) {
    if (tOnGlibThread) {
        fn();
        return;
    }
    struct Job {
        std::function<void()> fn;
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
    };
    auto job = std::make_shared<Job>();
    job->fn = std::move(fn);
    auto* holder = new std::shared_ptr<Job>(job);
    g_main_context_invoke_full(
            mContext, G_PRIORITY_DEFAULT,
            [](gpointer ud) -> gboolean {
                auto j = *static_cast<std::shared_ptr<Job>*>(ud);
                j->fn();
                std::lock_guard lk(j->m);
                j->done = true;
                j->cv.notify_all();
                return G_SOURCE_REMOVE;
            },
            holder, [](gpointer ud) { delete static_cast<std::shared_ptr<Job>*>(ud); });
    std::unique_lock lk(job->m);
    job->cv.wait(lk, [&] { return job->done; });
}

GAsyncResult* QmiModem::call(std::function<void(GAsyncReadyCallback, gpointer)> start,
                             unsigned timeoutMs) {
    CHECK(!tOnGlibThread) << "QmiModem::call() on the GLib thread would deadlock";
    struct Waiter {
        std::mutex m;
        std::condition_variable cv;
        GAsyncResult* res = nullptr;
        bool done = false;
    };
    auto waiter = std::make_shared<Waiter>();
    runOnLoop([&] {
        auto* holder = new std::shared_ptr<Waiter>(waiter);
        start(
                [](GObject*, GAsyncResult* res, gpointer ud) {
                    auto* h = static_cast<std::shared_ptr<Waiter>*>(ud);
                    auto w = *h;
                    delete h;
                    std::lock_guard lk(w->m);
                    if (w->done) return; /* caller already gave up */
                    w->res = G_ASYNC_RESULT(g_object_ref(res));
                    w->done = true;
                    w->cv.notify_all();
                },
                holder);
    });
    std::unique_lock lk(waiter->m);
    if (!waiter->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                             [&] { return waiter->done; })) {
        waiter->done = true;
        return nullptr;
    }
    return waiter->res;
}

/*
 * msm8994 modem: only DPM (and IPA/SSCTL/...) are published over QRTR.
 * DMS/NAS/UIM/WMS/VOICE/WDS/WDA live behind the QMUX control port
 * DATA5_CNTL, which the modem only opens after a DPM OPEN_PORT over QRTR
 * (the DPM client has to stay allocated). rpmsg_wwan_ctrl then exposes it
 * as /dev/wwan0qmi0.
 *
 * The QRTR QmiDevice is reused across attempts and closed (not just
 * unreffed) once the port is open: leaving one behind per attempt leaked
 * kernel ns lookups until the global QRTR_NS_MAX_LOOKUPS (128) was hit and
 * nothing could resolve services any more.
 */
static constexpr const char* kQmuxPath = "/dev/wwan0qmi0";

static int dataPropInt(const char* name, int def) {
    return android::base::GetIntProperty(std::string("persist.vendor.qmiril.data.") + name, def);
}

std::string ipaAttribute(const char* name) {
    const std::string iface =
            android::base::GetProperty("persist.vendor.qmiril.data.ipa_iface", "rmnet_ipa0");
    std::string value;
    if (!android::base::ReadFileToString("/sys/class/net/" + iface + "/device/" + name, &value))
        return "";
    return android::base::Trim(value);
}

static uint32_t ipaEndpoint(const char* prop, const char* attribute, uint32_t def) {
    uint32_t id = def;
    if (!android::base::ParseUint(ipaAttribute(attribute), &id)) id = def;
    return dataPropInt(prop, id);
}

uint32_t ipaModemRxEndpoint() {
    return ipaEndpoint("hw_rx", "modem/tx_endpoint_id", 4);
}

uint32_t ipaModemTxEndpoint() {
    return ipaEndpoint("hw_tx", "modem/rx_endpoint_id", 5);
}

QmiClient* QmiModem::allocateOn(QmiDevice* device, QmiService service, bool required) {
    g_autoptr(GError) err = nullptr;
    GAsyncResult* res = call([&](GAsyncReadyCallback cb, gpointer ud) {
        qmi_device_allocate_client(device, service, QMI_CID_NONE, 10, nullptr, cb, ud);
    });
    QmiClient* client = res ? qmi_device_allocate_client_finish(device, res, &err) : nullptr;
    if (res) g_object_unref(res);
    if (!client) {
        LOG(required ? ERROR : WARNING)
                << "allocate " << qmi_service_get_string(service) << ": "
                << (err ? err->message : "timeout");
    }
    return client;
}

QmiClient* QmiModem::allocate(QmiService service, bool required) {
    return allocateOn(mDevice, service, required);
}

QmiMessage* QmiModem::rawCommand(QmiClient* client, guint16 messageId, const RawTlvs& tlvs,
                                 GError** error, guint timeoutSec) {
    if (!client || !mDevice) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_WRONG_STATE, "client not allocated");
        return nullptr;
    }
    QmiMessage* req = qmi_message_new(qmi_client_get_service(client), qmi_client_get_cid(client),
                                      qmi_client_get_next_transaction_id(client), messageId);
    for (const auto& [type, data] : tlvs) {
        if (!qmi_message_add_raw_tlv(req, type, data.data(), data.size(), error)) {
            qmi_message_unref(req);
            return nullptr;
        }
    }
    return sendRaw(req, error, timeoutSec);
}

QmiMessage* QmiModem::rawServiceCommand(QmiService service, guint16 messageId,
                                        const RawTlvs& tlvs, GError** error, guint timeoutSec) {
    QmiDevice* device = mDevice;
    if (!device) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_WRONG_STATE, "no QMI port");
        return nullptr;
    }
    guint8 cid = 0;
    guint16 transaction = 0;
    {
        std::lock_guard lk(mRawLock);
        if (auto it = mRawCids.find(service); it != mRawCids.end()) cid = it->second;
        if (++mRawTransaction == 0) mRawTransaction = 1;
        transaction = mRawTransaction;
    }
    if (!cid) {
        /* CTL ALLOCATE CID: TLV 0x01 service; response TLV 0x01 {service, cid} */
        constexpr guint16 kCtlAllocateCid = 0x0022;
        QmiMessage* req = qmi_message_new(QMI_SERVICE_CTL, 0, 0, kCtlAllocateCid);
        const guint8 svc = static_cast<guint8>(service);
        if (!qmi_message_add_raw_tlv(req, 0x01, &svc, 1, error)) {
            qmi_message_unref(req);
            return nullptr;
        }
        QmiMessage* resp = sendRaw(req, error, 10);
        if (!resp) return nullptr;
        guint16 len = 0;
        const guint8* info = qmi_message_get_raw_tlv(resp, 0x01, &len);
        if (info && len >= 2 && info[0] == svc) cid = info[1];
        qmi_message_unref(resp);
        if (!cid) {
            g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_FAILED, "no CID for service");
            return nullptr;
        }
        LOG(INFO) << "raw QMI client for service " << qmi_service_get_string(service) << ": cid "
                  << int(cid);
        std::lock_guard lk(mRawLock);
        mRawCids[service] = cid;
    }
    QmiMessage* req = qmi_message_new(service, cid, transaction, messageId);
    for (const auto& [type, data] : tlvs) {
        if (!qmi_message_add_raw_tlv(req, type, data.data(), data.size(), error)) {
            qmi_message_unref(req);
            return nullptr;
        }
    }
    return sendRaw(req, error, timeoutSec);
}

void QmiModem::dispatchRawIndication(QmiMessage* message) {
    QmiService service = qmi_message_get_service(message);
    std::vector<std::function<void(QmiMessage*)>> handlers;
    {
        std::lock_guard lk(mRawLock);
        for (const auto& [s, h] : mRawHandlers)
            if (s == service) handlers.push_back(h);
    }
    for (auto& h : handlers) h(message);
}

QmiMessage* QmiModem::sendRaw(QmiMessage* req, GError** error, guint timeoutSec) {
    QmiDevice* device = mDevice;
    if (!device) {
        qmi_message_unref(req);
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_WRONG_STATE, "no QMI port");
        return nullptr;
    }
    GAsyncResult* res = call(
            [&](GAsyncReadyCallback cb, gpointer ud) {
                qmi_device_command_full(device, req, nullptr, timeoutSec, nullptr, cb, ud);
            },
            (timeoutSec + 5) * 1000);
    qmi_message_unref(req);
    if (!res) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_TIMEOUT, "request timed out");
        return nullptr;
    }
    QmiMessage* resp = qmi_device_command_full_finish(device, res, error);
    g_object_unref(res);
    if (!resp) return nullptr;
    /* Result TLV: 16-bit result, 16-bit QMI error */
    guint16 len = 0;
    const guint8* result = qmi_message_get_raw_tlv(resp, 0x02, &len);
    if (!result || len < 4) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_INVALID_MESSAGE, "no result TLV");
        qmi_message_unref(resp);
        return nullptr;
    }
    if (result[0] | result[1] << 8) {
        guint16 code = result[2] | result[3] << 8;
        g_set_error(error, QMI_PROTOCOL_ERROR, code, "QMI protocol error (%u): '%s'", code,
                    qmi_protocol_error_get_string(static_cast<QmiProtocolError>(code)));
        qmi_message_unref(resp);
        return nullptr;
    }
    return resp;
}

bool QmiModem::openQmuxPort() {
    g_autoptr(GError) err = nullptr;
    auto* in = qmi_message_dpm_open_port_input_new();
    /* DATA5_CNTL is a *control* port (qmicli ctrl-port-name); putting it in the
     * Software Data Ports TLV is accepted by the modem but never opens it. */
    g_autoptr(GArray) ctrl =
            g_array_new(FALSE, FALSE, sizeof(QmiMessageDpmOpenPortInputControlPortsElement));
    QmiMessageDpmOpenPortInputControlPortsElement c{
            .port_name = const_cast<gchar*>("DATA5_CNTL"),
            .endpoint_type = QMI_DATA_ENDPOINT_TYPE_EMBEDDED,
            .interface_number = static_cast<guint32>(dataPropInt("ep_iface", 1)),
    };
    g_array_append_val(ctrl, c);
    qmi_message_dpm_open_port_input_set_control_ports(in, ctrl, nullptr);

    g_autoptr(GArray) hw =
            g_array_new(FALSE, FALSE, sizeof(QmiMessageDpmOpenPortInputHardwareDataPortsElement));
    QmiMessageDpmOpenPortInputHardwareDataPortsElement h{
            .endpoint_type = QMI_DATA_ENDPOINT_TYPE_EMBEDDED,
            .interface_number = static_cast<guint32>(dataPropInt("ep_iface", 1)),
            .rx_endpoint_number = ipaModemRxEndpoint(),
            .tx_endpoint_number = ipaModemTxEndpoint(),
    };
    g_array_append_val(hw, h);
    qmi_message_dpm_open_port_input_set_hardware_data_ports(in, hw, nullptr);

    auto out = qmiSync(dpm, qmi_client_dpm_open_port, qmi_client_dpm_open_port_finish,
                       qmi_message_dpm_open_port_output_get_result,
                       qmi_message_dpm_open_port_output_unref, in, &err);
    qmi_message_dpm_open_port_input_unref(in);
    if (!out) {
        LOG(ERROR) << "dpm open_port: " << err->message;
        return false;
    }
    LOG(INFO) << "DPM opened DATA5_CNTL + hw data port";
    dpmPortOpen = true;
    /*
     * The modem only creates the DATA5_CNTL SMD channel once the DPM
     * client is gone (qmicli exiting did it; re-sending OPEN_PORT on a
     * held client never did). Release the CID and close the QRTR device,
     * which also closes its socket and frees its ns lookups.
     */
    QmiDevice* qrtr = mQrtrDevice;
    QmiClientDpm* client = dpm;
    dpm = nullptr;
    mQrtrDevice = nullptr;
    GAsyncResult* res = call([&](GAsyncReadyCallback cb, gpointer ud) {
        qmi_device_release_client(qrtr, QMI_CLIENT(client),
                                  QMI_DEVICE_RELEASE_CLIENT_FLAGS_RELEASE_CID, 5, nullptr, cb, ud);
    });
    if (res) {
        g_autoptr(GError) rerr = nullptr;
        if (!qmi_device_release_client_finish(qrtr, res, &rerr))
            LOG(WARNING) << "dpm release: " << rerr->message;
        g_object_unref(res);
    }
    res = call([&](GAsyncReadyCallback cb, gpointer ud) {
        qmi_device_close_async(qrtr, 5, nullptr, cb, ud);
    });
    if (res) {
        g_autoptr(GError) cerr = nullptr;
        qmi_device_close_finish(qrtr, res, &cerr);
        g_object_unref(res);
    }
    runOnLoop([&] {
        g_object_unref(client);
        g_object_unref(qrtr);
        /* closing the bus socket frees its kernel ns lookups (they are only
         * dropped on socket close; they otherwise pile up per attempt) */
        g_clear_object(&mBus);
    });
    return true;
}

/* The connection all clients are allocated on */
void QmiModem::useDevice(QmiDevice* device) {
    mDevice = device;
    runOnLoop([this, device] {
        g_signal_connect(device, QMI_DEVICE_SIGNAL_INDICATION,
                         G_CALLBACK(+[](QmiDevice*, GByteArray* message, gpointer self) {
                             static_cast<QmiModem*>(self)->dispatchRawIndication(
                                     reinterpret_cast<QmiMessage*>(message));
                         }),
                         this);
    });
    /*
     * The connection goes away when the modem stops or restarts. Start
     * over from scratch (init restarts the service): the DPM port has to
     * be opened again and every client reallocated.
     */
    runOnLoop([device] {
        g_signal_connect(device, QMI_DEVICE_SIGNAL_REMOVED,
                         G_CALLBACK(+[](QmiDevice*, gpointer) {
                             LOG(ERROR) << "modem connection removed, restarting";
                             _exit(1);
                         }),
                         nullptr);
    });
}

/*
 * SM6125 and later offer every service over QRTR. Older modems, like the
 * msm8994's, only announce DPM and a few others there and hide the rest
 * behind the QMUX port.
 */
bool QmiModem::openQrtrDirect() {
    g_autoptr(GError) err = nullptr;
    GAsyncResult* res = call([this](GAsyncReadyCallback cb, gpointer ud) {
        qrtr_bus_wait_for_node(mBus, 0, 10000, nullptr, cb, ud);
    });
    if (!res) return false;
    g_autoptr(QrtrNode) node = qrtr_bus_wait_for_node_finish(mBus, res, &err);
    g_object_unref(res);
    if (!node) return false;

    g_autoptr(GArray) services = g_array_new(FALSE, FALSE, sizeof(guint32));
    const guint32 dmsService = QMI_SERVICE_DMS;
    g_array_append_val(services, dmsService);
    res = call([&](GAsyncReadyCallback cb, gpointer ud) {
        qrtr_node_wait_for_services(node, services, 3000, nullptr, cb, ud);
    });
    if (!res) return false;
    const gboolean offered = qrtr_node_wait_for_services_finish(node, res, &err);
    g_object_unref(res);
    if (!offered) return false;

    res = call([&](GAsyncReadyCallback cb, gpointer ud) {
        qmi_device_new_from_node(node, nullptr, cb, ud);
    });
    if (!res) return false;
    QmiDevice* device = qmi_device_new_from_node_finish(res, &err);
    g_object_unref(res);
    if (!device) {
        LOG(ERROR) << "QRTR QmiDevice: " << err->message;
        return false;
    }
    res = call([device](GAsyncReadyCallback cb, gpointer ud) {
        qmi_device_open(device, QMI_DEVICE_OPEN_FLAGS_NONE, 15, nullptr, cb, ud);
    });
    const gboolean opened = res && qmi_device_open_finish(device, res, &err);
    if (res) g_object_unref(res);
    if (!opened) {
        LOG(ERROR) << "QRTR open: " << (err ? err->message : "timeout");
        g_object_unref(device);
        return false;
    }
    useDevice(device);
    return true;
}

bool QmiModem::connectOnce() {
    g_autoptr(GError) err = nullptr;

    if (!mBus) {
        GAsyncResult* res = call([](GAsyncReadyCallback cb, gpointer ud) {
            qrtr_bus_new(1000, nullptr, cb, ud);
        });
        if (!res) return false;
        mBus = qrtr_bus_new_finish(res, &err);
        g_object_unref(res);
        if (!mBus) {
            LOG(ERROR) << "QRTR bus: " << err->message;
            return false;
        }
    }

    if (access(kQmuxPath, F_OK) != 0 && openQrtrDirect()) goto clients;

    /* 1. QRTR device + DPM client, only while DATA5_CNTL is missing */
    if (access(kQmuxPath, F_OK) == 0) goto qmux;
    if (!mQrtrDevice) {
        GAsyncResult* res = call([this](GAsyncReadyCallback cb, gpointer ud) {
            qrtr_bus_wait_for_node(mBus, 0, 10000, nullptr, cb, ud);
        });
        if (!res) return false;
        g_autoptr(QrtrNode) node = qrtr_bus_wait_for_node_finish(mBus, res, &err);
        g_object_unref(res);
        if (!node) {
            LOG(WARNING) << "modem QRTR node 0 not up: " << err->message;
            return false;
        }
        res = call([&](GAsyncReadyCallback cb, gpointer ud) {
            qmi_device_new_from_node(node, nullptr, cb, ud);
        });
        if (!res) return false;
        QmiDevice* device = qmi_device_new_from_node_finish(res, &err);
        g_object_unref(res);
        if (!device) {
            LOG(ERROR) << "QRTR QmiDevice: " << err->message;
            return false;
        }
        res = call([device](GAsyncReadyCallback cb, gpointer ud) {
            qmi_device_open(device, QMI_DEVICE_OPEN_FLAGS_NONE, 15, nullptr, cb, ud);
        });
        gboolean opened = res && qmi_device_open_finish(device, res, &err);
        if (res) g_object_unref(res);
        if (!opened) {
            LOG(ERROR) << "QRTR open: " << (err ? err->message : "timeout");
            g_object_unref(device);
            return false;
        }
        mQrtrDevice = device;
    }
    if (!dpm) {
        /* DPM is announced a little after the node comes up */
        dpm = QMI_CLIENT_DPM(allocateOn(mQrtrDevice, QMI_SERVICE_DPM, true));
        if (!dpm) return false;
    }

qmux:
    /* 2. DPM open port -> DATA5_CNTL -> /dev/wwan0qmi0 */
    if (access(kQmuxPath, F_OK) != 0) {
        if (!openQmuxPort()) return false;
    }
    for (int i = 0; i < 100 && access(kQmuxPath, R_OK | W_OK) != 0; i++)
        std::this_thread::sleep_for(100ms);
    if (access(kQmuxPath, R_OK | W_OK) != 0) {
        LOG(ERROR) << kQmuxPath << " not usable: " << strerror(errno);
        /* port may have been opened by someone else / lost: retry DPM next time */
        dpmPortOpen = false;
        return false;
    }

    /* 3. QMUX device on the control port */
    {
        g_autoptr(GFile) file = g_file_new_for_path(kQmuxPath);
        GAsyncResult* res = call([&](GAsyncReadyCallback cb, gpointer ud) {
            qmi_device_new(file, nullptr, cb, ud);
        });
        if (!res) return false;
        QmiDevice* device = qmi_device_new_finish(res, &err);
        g_object_unref(res);
        if (!device) {
            LOG(ERROR) << "QMUX QmiDevice: " << err->message;
            return false;
        }
        res = call([device](GAsyncReadyCallback cb, gpointer ud) {
            qmi_device_open(device, QMI_DEVICE_OPEN_FLAGS_NONE, 15, nullptr, cb, ud);
        });
        gboolean opened = res && qmi_device_open_finish(device, res, &err);
        if (res) g_object_unref(res);
        if (!opened) {
            LOG(ERROR) << "QMUX open: " << (err ? err->message : "timeout");
            g_object_unref(device);
            return false;
        }
        useDevice(device);
    }

clients:
    dms = QMI_CLIENT_DMS(allocate(QMI_SERVICE_DMS, true));
    nas = QMI_CLIENT_NAS(allocate(QMI_SERVICE_NAS, true));
    uim = QMI_CLIENT_UIM(allocate(QMI_SERVICE_UIM, true));
    if (!dms || !nas || !uim) {
        closeQmux();
        return false;
    }
    wms = QMI_CLIENT_WMS(allocate(QMI_SERVICE_WMS, false));
    voice = QMI_CLIENT_VOICE(allocate(QMI_SERVICE_VOICE, false));
    wds = QMI_CLIENT_WDS(allocate(QMI_SERVICE_WDS, false));
    wda = QMI_CLIENT_WDA(allocate(QMI_SERVICE_WDA, false));
    LOG(INFO) << "QMI clients: dms nas uim" << (wms ? " wms" : "")
              << (voice ? " voice" : "") << (wds ? " wds" : "") << (wda ? " wda" : "");
    setupSubscriptions();
    /* init reads the Bluetooth address from the modem once it answers */
    android::base::SetProperty("vendor.qmiril.modem_up", "1");
    return true;
}

/* ---------------- DSDS subscriptions ---------------- */

/* Not in libqmi: TLV 0x01 is the subscription (u8 from 0; u32 from 1 for DMS) */
constexpr guint16 kNasBindSubscription = 0x0045;
constexpr guint16 kVoiceBindSubscription = 0x0044;
constexpr guint16 kWmsBindSubscription = 0x004C;
constexpr guint16 kDmsBindSubscription = 0x0054;
constexpr guint16 kNasRegisterIndications = 0x0003;
constexpr guint16 kNasSetDualStandbyPref = 0x004B;
constexpr guint16 kNasDualStandbyPrefInd = 0x0047;
constexpr guint16 kNasSubscriptionInfoInd = 0x0048;
constexpr guint16 kNasGetSubscriptionInfo = 0x007C;
/* what this modem reports for its two subscriptions, should the query fail */
constexpr uint32_t kDefaultVsid[QmiModem::kSubs] = {0x10C01000, 0x10DC1000};

void QmiModem::release(QmiClient** client) {
    QmiDevice* device = mDevice;
    runOnLoop([&] {
        if (*client && device)
            qmi_device_release_client(device, *client, QMI_DEVICE_RELEASE_CLIENT_FLAGS_RELEASE_CID,
                                      5, nullptr, nullptr, nullptr);
        g_clear_object(client);
    });
}

bool QmiModem::bindSubscription(QmiClient* client, int sub) {
    if (!client) return false;
    g_autoptr(GError) err = nullptr;
    const QmiService service = qmi_client_get_service(client);
    if (service == QMI_SERVICE_WDS) {
        auto* in = qmi_message_wds_bind_subscription_input_new();
        qmi_message_wds_bind_subscription_input_set_subscription_id(
                in, sub ? QMI_SUBSCRIPTION_TYPE_SECONDARY : QMI_SUBSCRIPTION_TYPE_PRIMARY, nullptr);
        auto out = QMI_SYNC(wds, bind_subscription, QMI_CLIENT_WDS(client), in, &err);
        qmi_message_wds_bind_subscription_input_unref(in);
        if (!out) {
            LOG(WARNING) << "wds bind subscription " << sub << ": " << err->message;
            return false;
        }
        return true;
    }
    guint16 msg = 0;
    std::vector<uint8_t> value{static_cast<uint8_t>(sub)};
    switch (service) {
        case QMI_SERVICE_NAS:
            msg = kNasBindSubscription;
            break;
        case QMI_SERVICE_VOICE:
            msg = kVoiceBindSubscription;
            break;
        case QMI_SERVICE_WMS:
            msg = kWmsBindSubscription;
            break;
        case QMI_SERVICE_DMS:
            msg = kDmsBindSubscription;
            /* a QmiSubscriptionType, as for WDS: 0 is "default", the first one is 1 */
            value = {static_cast<uint8_t>(sub ? QMI_SUBSCRIPTION_TYPE_SECONDARY
                                              : QMI_SUBSCRIPTION_TYPE_PRIMARY),
                     0, 0, 0};
            break;
        default:
            LOG(ERROR) << "no subscription binding for " << qmi_service_get_string(service);
            return false;
    }
    QmiMessage* r = rawCommand(client, msg, {{0x01, value}}, &err);
    if (!r) {
        LOG(WARNING) << qmi_service_get_string(service) << " bind subscription " << sub << ": "
                     << (err ? err->message : "failed");
        return false;
    }
    qmi_message_unref(r);
    return true;
}

static void logTlvs(const char* what, QmiMessage* m) {
    std::string s;
    qmi_message_foreach_raw_tlv(
            m,
            [](guint8 type, const guint8* value, gsize length, gpointer ud) {
                *static_cast<std::string*>(ud) +=
                        " " + bytesToHex(&type, 1) + "=" + bytesToHex(value, length);
            },
            &s);
    LOG(INFO) << what << ":" << s;
}

/*
 * Runs on the connect thread once the primary clients exist. The primary set
 * is bound to subscription 0 explicitly (the modem would also take unbound
 * clients as primary); the secondary set is optional: a missing or unbound
 * client of subscription 1 is dropped, so that it can never act on
 * subscription 0 behind slot 2's back.
 */
void QmiModem::setupSubscriptions() {
    mSubs[0] = {dms, nas, wms, voice, wds, kDefaultVsid[0]};
    for (QmiClient* c : {QMI_CLIENT(nas), QMI_CLIENT(voice), QMI_CLIENT(wms), QMI_CLIENT(dms),
                         QMI_CLIENT(wds)})
        if (c) bindSubscription(c, 0);

    Subscription& s = mSubs[1];
    s = {};
    s.vsid = kDefaultVsid[1];
    s.nas = QMI_CLIENT_NAS(allocate(QMI_SERVICE_NAS, false));
    s.voice = QMI_CLIENT_VOICE(allocate(QMI_SERVICE_VOICE, false));
    s.wms = QMI_CLIENT_WMS(allocate(QMI_SERVICE_WMS, false));
    s.dms = QMI_CLIENT_DMS(allocate(QMI_SERVICE_DMS, false));
    s.wds = QMI_CLIENT_WDS(allocate(QMI_SERVICE_WDS, false));
    for (QmiClient** c : {reinterpret_cast<QmiClient**>(&s.nas),
                          reinterpret_cast<QmiClient**>(&s.voice),
                          reinterpret_cast<QmiClient**>(&s.wms),
                          reinterpret_cast<QmiClient**>(&s.dms),
                          reinterpret_cast<QmiClient**>(&s.wds)}) {
        if (*c && !bindSubscription(*c, 1)) release(c);
    }
    LOG(INFO) << "secondary subscription clients:" << (s.nas ? " nas" : "")
              << (s.voice ? " voice" : "") << (s.wms ? " wms" : "") << (s.dms ? " dms" : "")
              << (s.wds ? " wds" : "");

    /* NAS GET SUBSCRIPTION INFO on a bound client, TLV 0x13: u32 VSID */
    for (int i = 0; i < kSubs; i++) {
        if (!mSubs[i].nas) continue;
        g_autoptr(GError) err = nullptr;
        QmiMessage* r = rawCommand(QMI_CLIENT(mSubs[i].nas), kNasGetSubscriptionInfo, {}, &err);
        if (!r) {
            LOG(WARNING) << "nas subscription info " << i << ": " << (err ? err->message : "failed");
            continue;
        }
        guint16 len = 0;
        const guint8* v = qmi_message_get_raw_tlv(r, 0x13, &len);
        if (v && len >= 4) mSubs[i].vsid = v[0] | v[1] << 8 | v[2] << 16 | uint32_t(v[3]) << 24;
        logTlvs(("subscription " + std::to_string(i) + " info").c_str(), r);
        qmi_message_unref(r);
    }

    /* Dual standby preference (0x14) and subscription info (0x15) indications, logged */
    onRawIndication(QMI_SERVICE_NAS, [](QmiMessage* m) {
        guint16 id = qmi_message_get_message_id(m);
        if (id == kNasDualStandbyPrefInd) logTlvs("dual standby", m);
        else if (id == kNasSubscriptionInfoInd)
            logTlvs(("subscription info (cid " + std::to_string(qmi_message_get_client_id(m)) +
                     ")").c_str(), m);
    });
    g_autoptr(GError) err = nullptr;
    if (QmiMessage* r = rawCommand(QMI_CLIENT(nas), kNasRegisterIndications,
                                   {{0x14, {0x01}}, {0x15, {0x01}}}, &err))
        qmi_message_unref(r);
    else
        LOG(WARNING) << "nas dual standby indications: " << (err ? err->message : "failed");
}

/*
 * Whether a preference is in place after a request: the modem answers one that
 * already is with NoEffect. Takes the response.
 */
static bool applied(QmiMessage* response, const GError* error) {
    if (response) {
        qmi_message_unref(response);
        return true;
    }
    return g_error_matches(error, QMI_PROTOCOL_ERROR, QMI_PROTOCOL_ERROR_NO_EFFECT);
}

bool QmiModem::setActiveSubscriptions(uint64_t mask) {
    std::lock_guard lk(mStandbyLock);
    if (mask == mActiveMask) return true;
    std::vector<uint8_t> v(8);
    for (int i = 0; i < 8; i++) v[i] = (mask >> (8 * i)) & 0xff;
    g_autoptr(GError) err = nullptr;
    QmiMessage* r = rawCommand(QMI_CLIENT(nas), kNasSetDualStandbyPref, {{0x14, v}}, &err);
    if (!applied(r, err)) {
        LOG(WARNING) << "active subscriptions " << mask << ": " << (err ? err->message : "failed");
        return false;
    }
    LOG(INFO) << "active subscriptions mask " << mask;
    mActiveMask = mask;
    return true;
}

bool QmiModem::setDefaultDataSubscription(int sub) {
    g_autoptr(GError) err = nullptr;
    QmiMessage* r = rawCommand(QMI_CLIENT(nas), kNasSetDualStandbyPref,
                               {{0x12, {static_cast<uint8_t>(sub)}}}, &err);
    if (!applied(r, err)) {
        LOG(WARNING) << "default data subscription " << sub << ": "
                     << (err ? err->message : "failed");
        return false;
    }
    LOG(INFO) << "default data subscription " << sub;
    return true;
}

void QmiModem::closeQmux() {
    QmiDevice* device = mDevice;
    runOnLoop([&] {
        /* release CIDs on the modem, then drop our refs */
        Subscription& s = mSubs[1];
        for (QmiClient** c :
             {reinterpret_cast<QmiClient**>(&dms), reinterpret_cast<QmiClient**>(&nas),
              reinterpret_cast<QmiClient**>(&uim), reinterpret_cast<QmiClient**>(&wms),
              reinterpret_cast<QmiClient**>(&voice), reinterpret_cast<QmiClient**>(&wds),
              reinterpret_cast<QmiClient**>(&wda), reinterpret_cast<QmiClient**>(&s.dms),
              reinterpret_cast<QmiClient**>(&s.nas), reinterpret_cast<QmiClient**>(&s.wms),
              reinterpret_cast<QmiClient**>(&s.voice), reinterpret_cast<QmiClient**>(&s.wds)}) {
            if (*c && device)
                qmi_device_release_client(device, *c, QMI_DEVICE_RELEASE_CLIENT_FLAGS_RELEASE_CID,
                                          5, nullptr, nullptr, nullptr);
            g_clear_object(c);
        }
        mSubs[0] = {};
        if (device) qmi_device_close_async(device, 5, nullptr, nullptr, nullptr);
    });
    {
        std::lock_guard lk(mRawLock);
        mRawCids.clear();
    }
    g_clear_object(&mDevice);
}

/* ---------------- helpers ---------------- */

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const uint8_t* data, size_t len) {
    std::string out;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = data[i] << 16;
        if (i + 1 < len) v |= data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += i + 1 < len ? kB64[(v >> 6) & 63] : '=';
        out += i + 2 < len ? kB64[v & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> base64Decode(const std::string& text) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : text) {
        const char* p = c ? strchr(kB64, c) : nullptr;
        if (!p) continue; /* padding, whitespace */
        v = (v << 6) | static_cast<uint32_t>(p - kB64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((v >> bits) & 0xff);
        }
    }
    return out;
}

std::string bytesToHex(const uint8_t* data, size_t len) {
    static const char* digits = "0123456789ABCDEF";
    std::string s;
    s.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        s += digits[data[i] >> 4];
        s += digits[data[i] & 0xf];
    }
    return s;
}

std::string garrayToHex(GArray* array) {
    if (!array) return "";
    return bytesToHex(reinterpret_cast<const uint8_t*>(array->data), array->len);
}

std::vector<uint8_t> hexToBytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

GArray* hexToGArray(const std::string& hex) {
    auto bytes = hexToBytes(hex);
    GArray* a = g_array_sized_new(FALSE, FALSE, 1, bytes.size());
    if (!bytes.empty()) g_array_append_vals(a, bytes.data(), bytes.size());
    return a;
}

GArray* simPathToGArray(const std::string& path) {
    GArray* a = g_array_new(FALSE, FALSE, 1);
    for (size_t i = 0; i + 3 < path.size(); i += 4) {
        unsigned v = std::stoul(path.substr(i, 4), nullptr, 16);
        guint8 lo = v & 0xff, hi = (v >> 8) & 0xff;
        g_array_append_val(a, lo);
        g_array_append_val(a, hi);
    }
    return a;
}

std::string ipv4ToString(uint32_t addr) {
    /* libqmi returns host-order integers, most significant byte first */
    char buf[INET_ADDRSTRLEN];
    uint32_t be = htonl(addr);
    inet_ntop(AF_INET, &be, buf, sizeof(buf));
    return buf;
}

std::string ipv6ToString(GArray* addr) {
    if (!addr || addr->len < 8) return "";
    /* libqmi: array of 8 guint16 in host order */
    uint8_t raw[16];
    for (int i = 0; i < 8; i++) {
        uint16_t v = g_array_index(addr, guint16, i);
        raw[i * 2] = v >> 8;
        raw[i * 2 + 1] = v & 0xff;
    }
    char buf[INET6_ADDRSTRLEN];
    inet_ntop(AF_INET6, raw, buf, sizeof(buf));
    return buf;
}

}  // namespace oneplus2::radio
