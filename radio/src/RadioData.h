/*
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <array>
#include <map>
#include <mutex>

#include <libminradio/data/RadioData.h>

#include "Qmi.h"

namespace oneplus2::radio {

class RadioData : public ::android::hardware::radio::minimal::RadioData {
  public:
    using ::android::hardware::radio::minimal::RadioData::RadioData;
    void setupIndications();

  protected:
    ::ndk::ScopedAStatus setupDataCall(
            int32_t serial, ::aidl::android::hardware::radio::AccessNetwork accessNetwork,
            const ::aidl::android::hardware::radio::data::DataProfileInfo& dataProfileInfo,
            bool roamingAllowed, ::aidl::android::hardware::radio::data::DataRequestReason reason,
            const std::vector<::aidl::android::hardware::radio::data::LinkAddress>& addresses,
            const std::vector<std::string>& dnses, int32_t pduSessionId,
            const std::optional<::aidl::android::hardware::radio::data::SliceInfo>& sliceInfo,
            bool matchAllRuleAllowed) override;
    ::ndk::ScopedAStatus deactivateDataCall(
            int32_t serial, int32_t cid,
            ::aidl::android::hardware::radio::data::DataRequestReason reason) override;

    ::ndk::ScopedAStatus startHandover(int32_t serial, int32_t callId) override;
    ::ndk::ScopedAStatus cancelHandover(int32_t serial, int32_t callId) override;
    ::ndk::ScopedAStatus allocatePduSessionId(int32_t serial) override;
    ::ndk::ScopedAStatus releasePduSessionId(int32_t serial, int32_t id) override;

  private:
    /*
     * One PDN per slot: each has its own WDS client (a client carries one
     * call) bound to its own QMAP mux id and rmnet link. ("Slots" are PDN
     * slots of this SIM slot's subscription; the second subscription's get
     * mux ids and rmnet links of their own, after the first one's.)
     */
    static constexpr int kSlots = 4;
    int sub() const { return subForSlot(mContext->getSlotIndex()); }
    QmiClientWds* subWds() const { return QmiModem::get().sub(sub()).wds; }
    struct Slot {
        QmiClientWds* wds = nullptr;
        bool bound = false;
        QmiClient* qos = nullptr; /* bound to the same mux, reports bearers */
        std::map<guint32, ::aidl::android::hardware::radio::data::QosSession> flows;
    };
    struct IfAddr {
        std::string ifname;
        uint32_t ip = 0;
        int prefix = 0;
        bool v6 = false;
        std::array<uint8_t, 16> ip6{};
    };
    struct Call {
        int slot = 0;
        guint32 handle = 0;
        bool v6 = false;
        IfAddr addr;
        ::aidl::android::hardware::radio::data::SetupDataCallResult result;
    };

    void doSetup(int32_t serial, ::aidl::android::hardware::radio::data::DataProfileInfo profile);
    bool prepareDataPath();
    QmiClientWds* slotClient(int slot);
    bool bindSlot(int slot);
    int muxId(int slot) const;
    std::string slotIfname(int slot) const;
    void watchSlot(int slot);
    void setupQos(int slot, bool v6);
    void onQosIndication(QmiMessage* message);
    void publishQos(int slot);
    int imsProfileIndex(const ::aidl::android::hardware::radio::data::DataProfileInfo& profile);
    std::string fullApnName(const std::string& apn);
    std::vector<std::string> pcscfAddresses(QmiClientWds* wds);
    bool startNetwork(int slot, const ::aidl::android::hardware::radio::data::DataProfileInfo& profile,
                      QmiWdsIpFamily family, int profileIndex, guint32* handle);
    int mLastEndVerbose = 0;
    void dropCall(int32_t cid, bool notify);

    SerialExecutor mExec{"qmiril-data"};
    std::array<Slot, kSlots> mSlots;
    std::mutex mCallLock;
    std::map<int32_t, Call> mCalls; /* cid -> call */
    uint16_t mPduSessionIds = 0;    /* bit n: id n+1 handed out */
};

}  // namespace oneplus2::radio
