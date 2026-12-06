/*
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "qmiril"

#include "RadioConfig.h"

#include <libminradio/debug.h>
#include <libminradio/response.h>

#include "State.h"

#define RADIO_MODULE "Config"

namespace oneplus2::radio {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::ndk::ScopedAStatus;
namespace aidl = ::aidl::android::hardware::radio::config;
namespace aidlSim = ::aidl::android::hardware::radio::sim;

RadioConfig::RadioConfig() {
    for (int slot = 0; slot < QmiModem::kSubs; slot++) {
        State::get(slot).addSimListener([this] {
            indicate()->simSlotsStatusChanged(RadioIndicationType::UNSOLICITED, slots());
        });
    }
}

/* Physical slot N is logical slot N (subscription N): the mapping is fixed. */
std::vector<aidl::SimSlotStatus> RadioConfig::slots() {
    std::vector<aidl::SimSlotStatus> out;
    for (int slot = 0; slot < QmiModem::kSubs; slot++) {
        auto sim = State::get(slot).sim();
        out.push_back({
                .cardState = sim.valid ? sim.card.cardState : aidlSim::CardStatus::STATE_ABSENT,
                .atr = "",
                .eid = "",
                .portInfo = {{
                        .iccId = sim.card.iccid,
                        .logicalSlotId = slot,
                        .portActive = true,
                }},
        });
    }
    return out;
}

ScopedAStatus RadioConfig::getSimSlotsStatus(int32_t serial) {
    LOG_CALL;
    respond()->getSimSlotsStatusResponse(noError(serial), slots());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getNumOfLiveModems(int32_t serial) {
    LOG_CALL;
    respond()->getNumOfLiveModemsResponse(noError(serial), QmiModem::kSubs);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getPhoneCapability(int32_t serial) {
    LOG_CALL;
    aidl::PhoneCapability cap{
            .maxActiveData = 1,
            .maxActiveInternetData = 1,
            .isInternetLingeringSupported = false,
            .logicalModemIds = {0, 1},
    };
    respond()->getPhoneCapabilityResponse(noError(serial), cap);
    return ScopedAStatus::ok();
}

/*
 * Single or dual SIM mode: both subscriptions stay in the modem either way,
 * which of them stand by follows the cards (RadioSim).
 */
ScopedAStatus RadioConfig::setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) {
    LOG_CALL << int(numOfLiveModems);
    if (numOfLiveModems == 1 || numOfLiveModems == 2)
        respond()->setNumOfLiveModemsResponse(noError(serial));
    else
        respond()->setNumOfLiveModemsResponse(errorResponse(serial, RadioError::INVALID_ARGUMENTS));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setPreferredDataModem(int32_t serial, int8_t modemId) {
    LOG_CALL << int(modemId);
    if (modemId < 0 || modemId >= QmiModem::kSubs) {
        respond()->setPreferredDataModemResponse(
                errorResponse(serial, RadioError::INVALID_ARGUMENTS));
        return ScopedAStatus::ok();
    }
    mExec.post([this, serial, modemId] {
        if (!QmiModem::get().isReady()) {
            respond()->setPreferredDataModemResponse(
                    errorResponse(serial, RadioError::RADIO_NOT_AVAILABLE));
            return;
        }
        bool okay = QmiModem::get().setDefaultDataSubscription(modemId);
        respond()->setPreferredDataModemResponse(
                okay ? noError(serial) : errorResponse(serial, RadioError::INTERNAL_ERR));
    });
    return ScopedAStatus::ok();
}

}  // namespace oneplus2::radio
