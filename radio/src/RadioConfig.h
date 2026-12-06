/*
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <libminradio/config/RadioConfig.h>

#include "Qmi.h"

namespace oneplus2::radio {

/* Two SIM slots, dual SIM dual standby: two logical modems, one data at a time. */
class RadioConfig : public ::android::hardware::radio::minimal::RadioConfig {
  public:
    RadioConfig();

  protected:
    ::ndk::ScopedAStatus getSimSlotsStatus(int32_t serial) override;
    ::ndk::ScopedAStatus getNumOfLiveModems(int32_t serial) override;
    ::ndk::ScopedAStatus getPhoneCapability(int32_t serial) override;
    ::ndk::ScopedAStatus setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) override;
    ::ndk::ScopedAStatus setPreferredDataModem(int32_t serial, int8_t modemId) override;

  private:
    std::vector<::aidl::android::hardware::radio::config::SimSlotStatus> slots();
    SerialExecutor mExec{"qmiril-config"};
};

}  // namespace oneplus2::radio
