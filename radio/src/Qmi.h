/*
 * QMI transport for the radio HAL.
 *
 * One GLib thread owns the QRTR bus, the QmiDevice and all QMI clients.
 * Binder methods hand work to a per-interface SerialExecutor; that worker
 * starts an async libqmi request on the GLib thread and waits for its result.
 * Indications are delivered on the GLib thread.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <libqmi-glib.h>

namespace oneplus2::radio {

/* Runs queued jobs in order on its own thread. */
class SerialExecutor {
  public:
    explicit SerialExecutor(std::string name);
    ~SerialExecutor();
    void post(std::function<void()> job);

  private:
    void loop();
    std::string mName;
    std::mutex mLock;
    std::condition_variable mCond;
    std::deque<std::function<void()>> mJobs;
    bool mStop = false;
    std::thread mThread;
};

/*
 * What the IPA driver publishes about its data path, under the IPA network
 * interface in sysfs. Empty when there is no such file.
 */
std::string ipaAttribute(const char* name);

/*
 * The IPA pipes of the modem's end of the data path, for DPM. The modem
 * receives on the pipe the AP sends on and the other way round. The
 * properties hw_rx and hw_tx under persist.vendor.qmiril.data. override.
 */
uint32_t ipaModemRxEndpoint();
uint32_t ipaModemTxEndpoint();

class QmiModem {
  public:
    static QmiModem& get();

    /* Starts the GLib thread and connects in the background. */
    void start();
    bool isReady() const { return mReady; }
    /* Called (on the GLib thread) once all clients are allocated. */
    void onReady(std::function<void()> cb);

    /* Run fn on the GLib thread and wait for it to finish. */
    void runOnLoop(std::function<void()> fn);

    /*
     * Start an async libqmi operation on the GLib thread and wait for its
     * GAsyncResult (caller unrefs). Returns nullptr on timeout.
     */
    GAsyncResult* call(std::function<void(GAsyncReadyCallback, gpointer)> start,
                       unsigned timeoutMs = 30000);

    /* Connect a GObject signal of a QMI client (handler runs on GLib thread). */
    template <typename Output>
    void onIndication(QmiClient* client, const char* signal,
                      std::function<void(Output*)> handler) {
        auto* h = new std::function<void(Output*)>(std::move(handler));
        runOnLoop([client, signal, h] {
            g_signal_connect_data(client, signal,
                                  G_CALLBACK(+[](QmiClient*, Output* out, gpointer ud) {
                                      (*static_cast<std::function<void(Output*)>*>(ud))(out);
                                  }),
                                  h, nullptr, GConnectFlags(0));
        });
    }

    /*
     * Every indication of a service on the QMUX port, raw, also those
     * libqmi does not describe (handler runs on the GLib thread).
     */
    void onRawIndication(QmiService service, std::function<void(QmiMessage*)> handler) {
        std::lock_guard lk(mRawLock);
        mRawHandlers.emplace_back(service, std::move(handler));
    }

    /* One more client of a service on the QMUX port (null on failure). */
    QmiClient* allocateExtra(QmiService service) { return allocate(service, false); }
    /* Give a client's CID back to the modem and clear the pointer. */
    void release(QmiClient** client);

    /*
     * Request with raw TLVs, for messages libqmi does not describe. Returns
     * the response (caller unrefs) or null with *error set, also for a QMI
     * error result.
     */
    using RawTlvs = std::vector<std::pair<guint8, std::vector<uint8_t>>>;
    QmiMessage* rawCommand(QmiClient* client, guint16 messageId, const RawTlvs& tlvs,
                           GError** error, guint timeoutSec = 10);

    /*
     * The same for a service libqmi has no client class for (CAT): a CID
     * from CTL, allocated on first use and kept until the port closes.
     */
    QmiMessage* rawServiceCommand(QmiService service, guint16 messageId, const RawTlvs& tlvs,
                                  GError** error, guint timeoutSec = 10);

    /*
     * Bind a client of a subscription-aware service (NAS, VOICE, WMS, DMS,
     * WDS) to subscription 0 (primary) or 1 (secondary). Unbound clients
     * act on the primary one.
     */
    bool bindSubscription(QmiClient* client, int sub);

    /*
     * Dual standby (NAS 0x004B, global): which subscriptions stand by
     * (bit 0 primary, bit 1 secondary) and which one carries data.
     * The mask is only sent when it changed.
     */
    bool setActiveSubscriptions(uint64_t mask);
    bool setDefaultDataSubscription(int sub);

    QmiClientDms* dms = nullptr;
    QmiClientNas* nas = nullptr;
    QmiClientUim* uim = nullptr;
    QmiClientWms* wms = nullptr;
    QmiClientVoice* voice = nullptr;
    QmiClientWds* wds = nullptr;
    QmiClientWda* wda = nullptr;
    QmiClientDpm* dpm = nullptr;  /* over QRTR, holds DATA5_CNTL open */
    /* DPM OPEN_PORT (DATA5_CNTL + hw data endpoint) done */
    std::atomic<bool> dpmPortOpen = false;

    /*
     * DSDS: the clients of each subscription. Subscription 0 is the set
     * above; subscription 1 has its own, bound to the secondary
     * subscription (members stay null when the modem refused them).
     */
    static constexpr int kSubs = 2;
    struct Subscription {
        QmiClientDms* dms = nullptr;
        QmiClientNas* nas = nullptr;
        QmiClientWms* wms = nullptr;
        QmiClientVoice* voice = nullptr;
        QmiClientWds* wds = nullptr;
        /* the modem's voice system id (ADSP voice session) of this subscription */
        uint32_t vsid = 0;
    };
    const Subscription& sub(int i) const { return mSubs[i < 0 || i >= kSubs ? 0 : i]; }

  private:
    QmiModem() = default;
    void glibThread();
    bool connectOnce();
    QmiClient* allocate(QmiService service, bool required);
    QmiClient* allocateOn(QmiDevice* device, QmiService service, bool required);
    void setupSubscriptions();
    bool openQmuxPort();
    bool openQrtrDirect();
    void useDevice(QmiDevice* device);
    void closeQmux();
    Subscription mSubs[kSubs];
    std::mutex mStandbyLock;
    uint64_t mActiveMask = 0; /* last mask sent, 0: none yet */

    GMainContext* mContext = nullptr;
    GMainLoop* mLoop = nullptr;
    std::thread mGlibThread;
    std::thread mConnectThread;
    QrtrBus* mBus = nullptr;
    QmiDevice* mQrtrDevice = nullptr; /* DPM */
    QmiDevice* mDevice = nullptr;     /* QRTR, or QMUX on /dev/wwan0qmi0 */
    QmiMessage* sendRaw(QmiMessage* req, GError** error, guint timeoutSec);
    std::mutex mRawLock;
    std::map<QmiService, guint8> mRawCids;
    std::vector<std::pair<QmiService, std::function<void(QmiMessage*)>>> mRawHandlers;
    void dispatchRawIndication(QmiMessage* message);
    guint16 mRawTransaction = 0;
    std::atomic<bool> mReady = false;
    std::mutex mReadyLock;
    std::vector<std::function<void()>> mReadyCallbacks;
};

/* Deleter-carrying owner for libqmi output messages. */
template <typename Out>
using QmiOut = std::unique_ptr<Out, void (*)(Out*)>;

/*
 * Synchronous libqmi request. Returns null (and sets *error) on transport
 * failure, timeout or a QMI error result.
 */
template <typename C, typename In, typename Out>
QmiOut<Out> qmiSync(C* client,
                    void (*start)(C*, In, guint, GCancellable*, GAsyncReadyCallback, gpointer),
                    Out* (*finish)(C*, GAsyncResult*, GError**),
                    gboolean (*getResult)(Out*, GError**), void (*unref)(Out*),
                    std::type_identity_t<In> input, GError** error, guint timeoutSec = 10) {
    if (!client) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_WRONG_STATE, "client not allocated");
        return QmiOut<Out>(nullptr, unref);
    }
    GAsyncResult* res = QmiModem::get().call(
            [&](GAsyncReadyCallback cb, gpointer ud) {
                start(client, input, timeoutSec, nullptr, cb, ud);
            },
            (timeoutSec + 5) * 1000);
    if (!res) {
        g_set_error(error, QMI_CORE_ERROR, QMI_CORE_ERROR_TIMEOUT, "request timed out");
        return QmiOut<Out>(nullptr, unref);
    }
    Out* out = finish(client, res, error);
    g_object_unref(res);
    if (!out) return QmiOut<Out>(nullptr, unref);
    if (!getResult(out, error)) {
        unref(out);
        return QmiOut<Out>(nullptr, unref);
    }
    return QmiOut<Out>(out, unref);
}

#define QMI_SYNC(svc, op, client, input, errp)                                                   \
    ::oneplus2::radio::qmiSync(client, qmi_client_##svc##_##op, qmi_client_##svc##_##op##_finish,  \
                             qmi_message_##svc##_##op##_output_get_result,                       \
                             qmi_message_##svc##_##op##_output_unref, input, errp)

/* HAL slot (SlotContext index, 1-based) -> subscription / physical slot (0-based) */
inline int subForSlot(unsigned slotIndex) {
    return slotIndex >= 1 && slotIndex <= QmiModem::kSubs ? static_cast<int>(slotIndex) - 1 : 0;
}

/* Small helpers */
std::string bytesToHex(const uint8_t* data, size_t len);
std::string garrayToHex(GArray* array);
std::vector<uint8_t> hexToBytes(const std::string& hex);
GArray* hexToGArray(const std::string& hex);
std::string ipv4ToString(uint32_t addr);
std::string ipv6ToString(GArray* addr);
std::string base64Encode(const uint8_t* data, size_t len);
std::vector<uint8_t> base64Decode(const std::string& text);
/* "3F007FFF" -> QMI UIM path (each 16-bit element little endian) */
GArray* simPathToGArray(const std::string& path);

}  // namespace oneplus2::radio
