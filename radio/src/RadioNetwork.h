/*
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <libminradio/network/RadioNetwork.h>

#include "Qmi.h"

namespace oneplus2::radio {

class RadioNetwork : public ::android::hardware::radio::minimal::RadioNetwork {
  public:
    using ::android::hardware::radio::minimal::RadioNetwork::RadioNetwork;

    /* Register NAS indications (call once the modem is ready, off the GLib thread). */
    void setupIndications();

  protected:
    ::ndk::ScopedAStatus getVoiceRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus getDataRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus getVoiceRadioTechnology(int32_t serial) override;
    ::ndk::ScopedAStatus getOperator(int32_t serial) override;
    ::ndk::ScopedAStatus getCellInfoList(int32_t serial) override;
    void onUpdatedResponseFunctions() override;
    ::ndk::ScopedAStatus getSignalStrength(int32_t serial) override;
    ::ndk::ScopedAStatus getNetworkSelectionMode(int32_t serial) override;
    ::ndk::ScopedAStatus setNetworkSelectionModeAutomatic(int32_t serial) override;
    ::ndk::ScopedAStatus setAllowedNetworkTypesBitmap(int32_t serial,
                                                      int32_t networkTypeBitmap) override;

  private:
    /* this slot's subscription's NAS client */
    int sub() const { return subForSlot(mContext->getSlotIndex()); }
    QmiClientNas* nas() const { return QmiModem::get().sub(sub()).nas; }

    struct Serving {
        bool ok = false;
        QmiNasRegistrationState reg = QMI_NAS_REGISTRATION_STATE_UNKNOWN;
        QmiNasAttachState cs = QMI_NAS_ATTACH_STATE_UNKNOWN;
        QmiNasAttachState ps = QMI_NAS_ATTACH_STATE_UNKNOWN;
        QmiNasRadioInterface rat = QMI_NAS_RADIO_INTERFACE_NONE;
        bool roaming = false;
        std::string mcc, mnc, name;
        uint32_t cid = 0;
        uint16_t lac = 0, tac = 0;
        bool imsVoice = false; /* LTE: IMS voice over PS supported (VoPS) */
    };
    Serving queryServing();
    std::string operatorName(const std::string& mcc, const std::string& mnc);
    ::aidl::android::hardware::radio::network::RegStateResult toRegState(const Serving& s,
                                                                        bool data);
    ::aidl::android::hardware::radio::network::SignalStrength querySignal();
    std::vector<::aidl::android::hardware::radio::network::CellInfo> cells();

    SerialExecutor mExec{"qmiril-net"};
};

}  // namespace oneplus2::radio
