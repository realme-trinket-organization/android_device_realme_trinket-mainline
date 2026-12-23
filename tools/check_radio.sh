#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check the radio layer of a phone that runs Android with root adb.
# Usage: check_radio.sh <serial> [number of SIMs inserted]
#
# Prints carrier names and states only, never an IMEI or a SIM number.

export ANDROID_SERIAL=${1:?usage: check_radio.sh <serial> [number of SIMs]}
sims=${2:-0}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2

[ "$(on_phone 'getprop sys.boot_completed')" = 1 ]; check $? "Android booted"
[ "$(on_phone 'getprop init.svc.vendor.radio-qmi')" = running ]; check $? "radio HAL running"

# Network, SIM, voice, messaging, data and modem, for both slots
n=$(on_phone 'service list' |
    grep -cE 'android\.hardware\.radio\.(network|sim|voice|messaging|data|modem)\.IRadio[A-Za-z]+/slot[12]')
[ "$n" = 12 ]; check $? "radio services for both slots ($n of 12)"

on_phone 'pm list features' | grep -qx 'feature:android.hardware.telephony.subscription'
check $? "telephony features declared"

baseband=$(on_phone 'getprop gsm.version.baseband')
[ -n "${baseband//,/}" ]; check $? "baseband version (${baseband:-none})"

# Without the OPPO NV file from the storage service the modem has no IMEI
n=$(on_phone 'for slot in 0 1; do cmd phone get-imei $slot; done' |
    sort -u | grep -cE '^Device IMEI: [0-9]{14,}$')
[ "$n" = 2 ]; check $? "an IMEI of its own for each slot ($n of 2)"

# The dial pad reads the carrier settings as it opens
on_phone 'input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard; am start -W -a android.intent.action.DIAL' >/dev/null
on_phone 'dumpsys activity activities | grep ResumedActivity' | grep -q dialer
check $? "dialer opens"

n=$(on_phone 'logcat -b crash -d' |
    grep -cE 'Process: com\.android\.(phone|dialer)|>>> [^ ]*(radio-service|com\.android\.phone)')
[ "$n" = 0 ]; check $? "no telephony crash ($n)"

# The radio library asks the HAL some things itself, for the carrier name and
# the cell list, and drops an answer that comes after the call returned
n=$(on_phone 'logcat -b all -d' | grep -c "Didn't get result for")
[ "$n" = 0 ]; check $? "radio library's own queries answered ($n lost)"

# The framework repeats the choice of data SIM, which the modem already has
n=$(on_phone 'logcat -b radio -d' | grep -c '< SET_PREFERRED_DATA_MODEM error')
[ "$n" = 0 ]; check $? "data SIM choice accepted ($n refused)"

states=$(on_phone 'getprop gsm.sim.state')
operators=$(on_phone 'getprop gsm.operator.alpha')
echo "SIM states: ${states:-none}, carriers: ${operators:-none}"
# Names come packed in 7-bit characters and can not be shown as they are
[ "$(wc -l <<<"$operators")" = 1 ]; check $? "carrier names are decoded"
if [ "$sims" -gt 0 ]; then
    n=$(tr ',' '\n' <<<"$states" | grep -cE '^(LOADED|READY)$')
    [ "$n" = "$sims" ]; check $? "SIMs ready ($n of $sims)"
    n=$(tr ',' '\n' <<<"$operators" | grep -c .)
    [ "$n" = "$sims" ]; check $? "SIMs registered to a carrier ($n of $sims)"
    # A modem that answers slot 2 with slot 1's network puts two carriers on one
    homes=$(on_phone 'getprop gsm.sim.operator.numeric')
    nets=$(on_phone 'getprop gsm.operator.numeric')
    if [ "$sims" = 2 ] && [ "${homes%,*}" != "${homes#*,}" ]; then
        [ "${nets%,*}" != "${nets#*,}" ]; check $? "two carriers on two networks ($nets)"
    fi
fi

exit $failed
