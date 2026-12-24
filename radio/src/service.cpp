/*
 * Radio HAL for Qualcomm modems reached over QRTR (QMI), built on libminradio
 * and libqmi. Written for the Nexus 6P (msm8994) on a mainline kernel.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "qmiril"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "Qmi.h"
#include "RadioConfig.h"
#include "RadioData.h"
#include "RadioIms.h"
#include "RadioMessaging.h"
#include "RadioModem.h"
#include "RadioNetwork.h"
#include "RadioSim.h"
#include "RadioVoice.h"

using namespace std::string_literals;
using ::android::hardware::radio::minimal::SlotContext;

namespace oneplus2::radio {

static std::vector<std::shared_ptr<ndk::ICInterface>> gHals;

template <typename T>
static std::shared_ptr<T> publish(const std::string& instanceSuffix,
                                  std::shared_ptr<SlotContext> context) {
    const auto instance = T::descriptor + "/"s + instanceSuffix;
    if (!AServiceManager_isDeclared(instance.c_str())) {
        LOG(WARNING) << instance << " not declared in VINTF, skipping";
        return nullptr;
    }
    auto hal = ndk::SharedRefBase::make<T>(context);
    gHals.push_back(hal);
    context->addHal(hal);
    CHECK_EQ(AServiceManager_addService(hal->asBinder().get(), instance.c_str()), STATUS_OK);
    LOG(INFO) << "published " << instance;
    return hal;
}

static void main() {
    android::base::InitLogging(nullptr, android::base::LogdLogger(android::base::RADIO));
    android::base::SetDefaultTag("qmiril");
    LOG(INFO) << "QMI radio HAL starting";

    /* Worker threads block on the modem, binder threads never do. */
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto config = ndk::SharedRefBase::make<RadioConfig>();
    gHals.push_back(config);
    CHECK_EQ(AServiceManager_addService(config->asBinder().get(),
                                        (RadioConfig::descriptor + "/default"s).c_str()),
             STATUS_OK);

    /* Dual SIM dual standby: HAL slot N is physical SIM slot N and modem subscription N-1. */
    struct Slot {
        std::shared_ptr<SlotContext> context;
        std::shared_ptr<RadioSim> sim;
        std::shared_ptr<RadioModem> modem;
        std::shared_ptr<RadioNetwork> network;
        std::shared_ptr<RadioData> data;
        std::shared_ptr<RadioMessaging> messaging;
        std::shared_ptr<RadioVoice> voice;
    };
    std::vector<Slot> slots;
    for (unsigned index = 1; index <= QmiModem::kSubs; index++) {
        const std::string name = "slot" + std::to_string(index);
        Slot s;
        s.context = std::make_shared<SlotContext>(index);
        s.sim = publish<RadioSim>(name, s.context);
        s.modem = publish<RadioModem>(name, s.context);
        s.network = publish<RadioNetwork>(name, s.context);
        s.data = publish<RadioData>(name, s.context);
        s.messaging = publish<RadioMessaging>(name, s.context);
        s.voice = publish<RadioVoice>(name, s.context);
        const auto instance = RadioIms::descriptor + "/"s + name;
        if (AServiceManager_isDeclared(instance.c_str())) {
            auto ims = ndk::SharedRefBase::make<RadioIms>(static_cast<int>(index) - 1);
            gHals.push_back(ims);
            CHECK_EQ(AServiceManager_addService(ims->asBinder().get(), instance.c_str()), STATUS_OK);
            LOG(INFO) << "published " << instance;
        }
        slots.push_back(std::move(s));
    }

    auto& qmi = QmiModem::get();
    qmi.onReady([slots] {
        auto& q = QmiModem::get();
        /* Runs on the connect thread: synchronous QMI calls are fine here. */
        /* One UIM client for both cards: its card status covers both slots. */
        {
            g_autoptr(GError) err = nullptr;
            auto* in = qmi_message_uim_register_events_input_new();
            qmi_message_uim_register_events_input_set_event_registration_mask(
                    in, QMI_UIM_EVENT_REGISTRATION_FLAG_CARD_STATUS, nullptr);
            auto out = QMI_SYNC(uim, register_events, q.uim, in, &err);
            qmi_message_uim_register_events_input_unref(in);
            if (!out) LOG(WARNING) << "uim register_events: " << err->message;
            std::vector<std::shared_ptr<RadioSim>> sims;
            for (auto& s : slots)
                if (s.sim) sims.push_back(s.sim);
            q.onIndication<QmiIndicationUimCardStatusOutput>(
                    QMI_CLIENT(q.uim), "card-status", [sims](QmiIndicationUimCardStatusOutput*) {
                        for (auto& sim : sims) sim->postRefresh();
                    });
        }
        for (auto& s : slots) {
            if (s.sim) s.sim->refreshCardStatus(false);
            if (s.network) s.network->setupIndications();
            if (s.messaging) s.messaging->setupIndications();
            if (s.voice) s.voice->setupIndications();
            if (s.data) s.data->setupIndications();
        }
        for (auto& s : slots) s.context->setConnected();
        LOG(INFO) << "radio HAL connected to the modem";
    });
    qmi.start();

    ABinderProcess_joinThreadPool();
    LOG(FATAL) << "radio HAL binder thread pool exited";
}

}  // namespace oneplus2::radio

int main() {
    oneplus2::radio::main();
    return EXIT_FAILURE;
}
