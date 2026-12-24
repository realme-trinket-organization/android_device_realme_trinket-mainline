#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check VoLTE on a phone that runs Android with root adb.
# Usage: check_ims.sh <serial> [slots that must be registered] [calls made]
# e.g.   check_ims.sh <serial> "1 2" 2
#
# The calls are counted from the radio log, so give only those made since
# the last boot. Prints states and counts only: IMS log lines carry phone
# numbers.

export ANDROID_SERIAL=${1:?usage: check_ims.sh <serial> [slots] [calls]}
slots=${2:-}
calls=${3:-0}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2

[ "$(on_phone 'getprop sys.boot_completed')" = 1 ]; check $? "Android booted"

on_phone 'pm list features' | grep -qx 'feature:android.hardware.telephony.ims'
check $? "IMS feature declared"

on_phone 'pm path com.android.telephony.imsmedia' | grep -q '^package:'
check $? "ImsMedia installed"

IFS=, read -r -a homes <<<"$(on_phone 'getprop gsm.sim.operator.numeric')"
for s in 0 1; do
    n=$((s + 1))
    [ "$(on_phone "cmd phone ims get-ims-service -s $s -d")" = com.android.imsstack ]
    check $? "slot $n: the IMS stack is the ImsService"
    case ${homes[$s]} in
    510*) # Indonesia
        on_phone "cmd phone cc get-value -s $s carrier_volte_available_bool" | grep -qw true
        check $? "slot $n (${homes[$s]}): VoLTE switched on"
        on_phone "cmd phone cc get-value -s $s hide_enhanced_4g_lte_bool" | grep -qw false
        check $? "slot $n (${homes[$s]}): VoLTE switch shown in Settings"
        ;;
    esac
done

# Without it Android sets up no IMS connection. 2 is "supported"
vops=$(on_phone 'dumpsys telephony.registry' |
    awk '/Phone Id=/ { split($0, a, "Phone Id="); id = a[2] + 0 }
         /^ *mServiceState=/ && /mVopsSupport = 2/ { print id + 1 }')
log=$(on_phone 'logcat -b all -d')
for n in $slots; do
    grep -qx "$n" <<<"$vops"; check $? "slot $n: the network offers voice over LTE"
    state=$(grep -aE "IMS registration state [0-9]+ on access network [0-9]+, slot $n\$" <<<"$log" |
        tail -n 1 | sed -E 's/.*registration state ([0-9]+).*/\1/')
    [ "$state" = 1 ]; check $? "slot $n: registered (state ${state:-never reported})"
done

if [ "$calls" -gt 0 ]; then
    # Type 2 is a voice call: it went over IMS, not over 2G
    n=$(grep -acE 'IMS traffic [0-9]+ start \(type 2\)' <<<"$log")
    [ "$n" -ge "$calls" ]; check $? "calls over IMS ($n of $calls)"
fi

n=$(on_phone 'logcat -b crash -d' |
    grep -cE '(Process: |>>> )com\.android\.(imsstack|telephony\.imsmedia)')
[ "$n" = 0 ]; check $? "no IMS crash ($n)"

exit $failed
