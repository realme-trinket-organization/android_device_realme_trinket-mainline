#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check how the radio log shows an incoming call. Ring the phone, answer,
# hang up, then run this.
# Usage: check_call.sh <serial>

export ANDROID_SERIAL=${1:?usage: check_call.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}

adb root >/dev/null && adb wait-for-device || exit 2
# The log lines carry the caller's number: print counts only
log=$(adb logcat -b radio -d | tr -d '\r')
calls() { grep -ac "< GET_CURRENT_CALLS {\[id=[0-9]*,$1,[^]]*,mt," <<<"$log"; }

[ "$(calls INCOMING)" -gt 0 ]; check $? "an incoming call rang"
n=$(calls '\(DIALING\|ALERTING\)')
[ "$n" = 0 ]; check $? "it was never reported as an outgoing call ($n reports)"
grep -aq '> ANSWER ' <<<"$log"; check $? "Android answered it"
[ "$(calls ACTIVE)" -gt 0 ]; check $? "it was connected"

exit $failed
