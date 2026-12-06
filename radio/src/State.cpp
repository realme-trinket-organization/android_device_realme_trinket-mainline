/*
 * SPDX-License-Identifier: Apache-2.0
 */
#include "State.h"

namespace oneplus2::radio {

State& State::get(int slot) {
    static State instances[2];
    return instances[slot == 1 ? 1 : 0];
}

SimSnapshot State::sim() const {
    std::lock_guard lk(mLock);
    return mSim;
}

void State::setSim(const SimSnapshot& s) {
    std::lock_guard lk(mLock);
    std::string iccid = mSim.card.iccid;
    mSim = s;
    /* the ICCID is read once per card: keep it while the card stays, a
     * card swapped in later is another one */
    if (mSim.card.iccid.empty() &&
        mSim.card.cardState == ::aidl::android::hardware::radio::sim::CardStatus::STATE_PRESENT)
        mSim.card.iccid = iccid;
}

void State::setIccid(const std::string& iccid) {
    std::lock_guard lk(mLock);
    mSim.card.iccid = iccid;
}

void State::addSimListener(std::function<void()> fn) {
    std::lock_guard lk(mLock);
    mSimListeners.push_back(std::move(fn));
}

void State::notifySimChanged() {
    std::vector<std::function<void()>> fns;
    {
        std::lock_guard lk(mLock);
        fns = mSimListeners;
    }
    for (auto& fn : fns) fn();
}

}  // namespace oneplus2::radio
