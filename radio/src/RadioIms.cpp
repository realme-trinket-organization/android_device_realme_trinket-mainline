/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "qmiril"

#include "RadioIms.h"

#include <android-base/logging.h>

namespace oneplus2::radio {

using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioResponseInfo;
using ::aidl::android::hardware::radio::RadioResponseType;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::ims;

static RadioResponseInfo ok(int32_t serial) {
    return {.type = RadioResponseType::SOLICITED, .serial = serial, .error = RadioError::NONE};
}

std::shared_ptr<aidl::IRadioImsResponse> RadioIms::respond() {
    std::lock_guard lk(mLock);
    return mResponse;
}

ScopedAStatus RadioIms::setResponseFunctions(
        const std::shared_ptr<aidl::IRadioImsResponse>& resp,
        const std::shared_ptr<aidl::IRadioImsIndication>& ind) {
    std::lock_guard lk(mLock);
    mResponse = resp;
    mIndication = ind;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::setSrvccCallInfo(int32_t serial, const std::vector<aidl::SrvccCall>&) {
    if (auto r = respond()) r->setSrvccCallInfoResponse(ok(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::updateImsRegistrationInfo(int32_t serial,
                                                  const aidl::ImsRegistration& registration) {
    LOG(INFO) << "IMS registration state " << static_cast<int>(registration.regState)
              << " on access network " << static_cast<int>(registration.accessNetworkType)
              << ", slot " << mSlot + 1;
    if (auto r = respond()) r->updateImsRegistrationInfoResponse(ok(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::startImsTraffic(int32_t serial, int32_t token, aidl::ImsTrafficType type,
                                        AccessNetwork, aidl::ImsCall::Direction) {
    LOG(INFO) << "IMS traffic " << token << " start (type " << static_cast<int>(type) << ")";
    if (auto r = respond()) r->startImsTrafficResponse(ok(serial), std::nullopt);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::stopImsTraffic(int32_t serial, int32_t token) {
    LOG(INFO) << "IMS traffic " << token << " stop";
    if (auto r = respond()) r->stopImsTrafficResponse(ok(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::triggerEpsFallback(int32_t serial, aidl::EpsFallbackReason) {
    if (auto r = respond()) r->triggerEpsFallbackResponse(ok(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::sendAnbrQuery(int32_t serial, aidl::ImsStreamType,
                                      aidl::ImsStreamDirection, int32_t) {
    if (auto r = respond()) r->sendAnbrQueryResponse(ok(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioIms::updateImsCallStatus(int32_t serial, const std::vector<aidl::ImsCall>&) {
    if (auto r = respond()) r->updateImsCallStatusResponse(ok(serial));
    return ScopedAStatus::ok();
}

}  // namespace oneplus2::radio
