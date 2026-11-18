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

  private:
    void doSetup(int32_t serial, ::aidl::android::hardware::radio::data::DataProfileInfo profile);
    bool prepareDataPath();
    bool startNetwork(const ::aidl::android::hardware::radio::data::DataProfileInfo& profile,
                      QmiWdsIpFamily family,
                      guint32* handle);
    int mLastEndVerbose = 0;
    void dropCall(int32_t cid, bool notify);

    SerialExecutor mExec{"qmiril-data"};
    bool mDataPathReady = false;
    std::mutex mCallLock;
    std::map<int32_t, guint32> mHandles; /* cid -> WDS packet data handle */
    std::map<int32_t, bool> mV6;         /* cid -> IPv6 call */
    struct IfAddr {
        std::string ifname;
        uint32_t ip = 0;
        int prefix = 0;
        bool v6 = false;
        std::array<uint8_t, 16> ip6{};
    };
    std::map<int32_t, IfAddr> mAddrs; /* cid -> address configured on the link */
};

}  // namespace oneplus2::radio
