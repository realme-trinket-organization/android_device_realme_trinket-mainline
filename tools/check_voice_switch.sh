#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check that the sound card's voice switch follows the SIM of a call: the radio
# HAL names the ADSP voice session in vendor.qmiril.call_vsid, and init turns
# the switch. No call is needed. Do not run it during a call.
# Usage: check_voice_switch.sh <serial>

export ANDROID_SERIAL=${1:?usage: check_voice_switch.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2
if [ "$(on_phone 'getprop vendor.qmiril.call_audio')" = 1 ]; then
    echo "a call is running" >&2
    exit 2
fi

rc=/vendor/etc/init/hw/init.realme_trinket.rc
before=$(on_phone 'getprop vendor.qmiril.call_vsid')

# One reader of the kernel log for the whole run, which says its PID first
exec 3< <(exec adb exec-out 'echo $$; exec cat /dev/kmsg')
reader=$!
read -r remote <&3
trap 'adb shell "kill $remote" 2>/dev/null; kill "$reader" 2>/dev/null' EXIT

# The last two are the IDs the radio HAL falls back to
for want in 11DC5000:Secondary 11C05000:Primary 10DC1000:Secondary 10C01000:Primary; do
    vsid=${want%:*} name=${want#*:}
    if ! adb shell "grep -q '^on property:vendor.qmiril.call_vsid=$vsid\$' $rc"; then
        check 1 "session $vsid turns the switch to $name"
        continue
    fi
    # init says when the command that turns the switch ends
    marker="check_voice_switch $$ $vsid"
    on_phone "echo '$marker' >/dev/kmsg; setprop vendor.qmiril.call_vsid $vsid"
    awk -v marker="$marker" 'index($0, marker) { seen = 1; next }
        seen && /tinymix/ && /exited|failed/ { exit }' <&3
    got=$(on_phone 'tinymix2 -D 0 get "Voice Subscription"')
    [[ $got == *"> $name"* ]]
    check $? "session $vsid turns the switch to $name"
done

# Leave the switch as the last call had it
on_phone "setprop vendor.qmiril.call_vsid ${before:-11C05000}"

exit $failed
