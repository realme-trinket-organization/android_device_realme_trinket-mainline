/*
 * IMS radio interface for an ImsService on the AP (the AOSP IMS stack).
 *
 * The modem runs no IMS of its own here: SIP and media are on the AP. What
 * Telephony asks of the radio for that is bookkeeping (registration state,
 * call state, SRVCC call info) and permission to start IMS traffic, which the
 * modem has no reason to refuse: the IMS PDN is already up.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/radio/ims/BnRadioIms.h>

#include <mutex>

namespace oneplus2::radio {

class RadioIms : public ::aidl::android::hardware::radio::ims::BnRadioIms {
  public:
    explicit RadioIms(int slot) : mSlot(slot) {}

    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse>& resp,
            const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsIndication>& ind)
            override;
    ::ndk::ScopedAStatus setSrvccCallInfo(
            int32_t serial,
            const std::vector<::aidl::android::hardware::radio::ims::SrvccCall>& calls) override;
    ::ndk::ScopedAStatus updateImsRegistrationInfo(
            int32_t serial,
            const ::aidl::android::hardware::radio::ims::ImsRegistration& registration) override;
    ::ndk::ScopedAStatus startImsTraffic(
            int32_t serial, int32_t token,
            ::aidl::android::hardware::radio::ims::ImsTrafficType type,
            ::aidl::android::hardware::radio::AccessNetwork accessNetwork,
            ::aidl::android::hardware::radio::ims::ImsCall::Direction direction) override;
    ::ndk::ScopedAStatus stopImsTraffic(int32_t serial, int32_t token) override;
    ::ndk::ScopedAStatus triggerEpsFallback(
            int32_t serial, ::aidl::android::hardware::radio::ims::EpsFallbackReason reason) override;
    ::ndk::ScopedAStatus sendAnbrQuery(
            int32_t serial, ::aidl::android::hardware::radio::ims::ImsStreamType mediaType,
            ::aidl::android::hardware::radio::ims::ImsStreamDirection direction,
            int32_t bitsPerSecond) override;
    ::ndk::ScopedAStatus updateImsCallStatus(
            int32_t serial,
            const std::vector<::aidl::android::hardware::radio::ims::ImsCall>& calls) override;

  private:
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> respond();
    const int mSlot;
    std::mutex mLock;
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> mResponse;
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsIndication> mIndication;
};

}  // namespace oneplus2::radio
