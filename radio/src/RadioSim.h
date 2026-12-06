/*
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <libminradio/sim/RadioSim.h>

#include "Qmi.h"

namespace oneplus2::radio {

class RadioSim : public ::android::hardware::radio::minimal::RadioSim {
  public:
    RadioSim(std::shared_ptr<::android::hardware::radio::minimal::SlotContext> context);

    /*
     * Query UIM card status, update this slot's state and put this card's
     * GW app on this slot's provisioning session (worker thread only).
     */
    void refreshCardStatus(bool notify);
    /* Safe from any thread (e.g. the GLib indication handler). */
    void postRefresh() { mExec.post([this] { refreshCardStatus(true); }); }

  protected:
    void onUpdatedResponseFunctions() override;

    ::ndk::ScopedAStatus getIccCardStatus(int32_t serial) override;
    ::ndk::ScopedAStatus getImsiForApp(int32_t serial, const std::string& aid) override;
    ::ndk::ScopedAStatus iccIoForApp(
            int32_t serial, const ::aidl::android::hardware::radio::sim::IccIo& iccIo) override;
    ::ndk::ScopedAStatus supplyIccPinForApp(int32_t serial, const std::string& pin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus supplyIccPukForApp(int32_t serial, const std::string& puk,
                                            const std::string& pin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                                     const std::string& authData,
                                                     const std::string& aid) override;
    ::ndk::ScopedAStatus sendEnvelopeWithStatus(int32_t serial,
                                                const std::string& contents) override;
    ::ndk::ScopedAStatus getFacilityLockForApp(int32_t serial, const std::string& facility,
                                               const std::string& password, int32_t serviceClass,
                                               const std::string& appId) override;

  private:
    /*
     * Slot N (0-based) is physical slot N and subscription N: its GW app
     * belongs on the primary (slot 1) or secondary (slot 2) provisioning
     * session.
     */
    int slot() const { return subForSlot(mContext->getSlotIndex()); }
    QmiUimSessionType gwSession() const;
    QmiUimSessionType cardSession() const;
    QmiUimSessionType nonProvSession() const;
    std::string readIccid();
    std::string readImsi();
    void sessionFor(const std::string& aid, QmiUimSessionType* type, GArray** aidArray);
    bool sendApdu(const std::vector<uint8_t>& apdu, std::vector<uint8_t>* resp);
    /* true when a session was changed (card status is stale then) */
    bool provision(guint16 gwPrimary, guint16 gwSecondary, GArray* cards);
    int mProvisionAttempts = 0;

    struct PinResult {
        ::aidl::android::hardware::radio::RadioError error;
        int retries;
    };
    PinResult pinResult(bool success, GError* err, int left, bool puk = false);
    ::aidl::android::hardware::radio::sim::IccIoResult doIccIo(
            const ::aidl::android::hardware::radio::sim::IccIo& io);
    SerialExecutor mExec{"qmiril-sim"};
};

}  // namespace oneplus2::radio
