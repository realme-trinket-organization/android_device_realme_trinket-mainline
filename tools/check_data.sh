#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check mobile data on a phone that runs Android with root adb, on the SIM
# that is selected for data. Turns Wi-Fi off and puts it back afterwards.
# Usage: check_data.sh <serial>
#
# Prints interface and carrier names only, never an address.

export ANDROID_SERIAL=${1:?usage: check_data.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }
# Over the cellular link: with Wi-Fi off there is no other
answers() { on_phone "ping -c 3 -W 5 ${1:-8.8.8.8}" | grep -qE ' [1-3] received'; }
routed() { on_phone 'ip -4 route show table all' | grep -qE '^default .*dev rmnet_data'; }
link() { on_phone 'ip -o -4 addr show up' | grep -oE 'rmnet_data[0-9]+' | head -1; }

adb root >/dev/null && adb wait-for-device || exit 2
[ "$(on_phone 'getprop sys.boot_completed')" = 1 ]; check $? "Android booted"

on_phone 'ls /sys/bus/platform/drivers/ipa/' | grep -q '\.ipa$'
check $? "IPA driver bound to the hardware"
on_phone 'ls /sys/class/net/' | grep -qx rmnet_ipa0
check $? "IPA network interface"

wifi=$(on_phone 'settings get global wifi_on')
since=$(on_phone 'date "+%m-%d %H:%M:%S.000"')
on_phone 'svc wifi disable; svc data enable; input keyevent KEYCODE_WAKEUP'
trap '[ "$wifi" = 0 ] || on_phone "svc wifi enable"' EXIT

# Android validates a network once its address and routes are in place. Until
# then, wait for that, or for the framework to fail the data call 20 times.
# adb ignores SIGPIPE, so logcat runs apart and is stopped here
if ! routed; then
    exec 3< <(exec adb logcat -T "$since" -b all)
    logcat=$!
    awk '/adbd/ { next } /CELLULAR] validation/ { exit }
        /onDataNetworkSetupDataFailed/ && ++n == 20 { exit }' <&3
    kill "$logcat" 2>/dev/null
    exec 3<&-
fi
iface=$(link)
[ -n "$iface" ]; check $? "data call has an address (${iface:-none})"

answers; check $? "8.8.8.8 answers on mobile data"
answers connectivitycheck.gstatic.com; check $? "names resolve on mobile data"

# A data path that stops with the screen off takes notifications with it
on_phone 'input keyevent KEYCODE_SLEEP'
# 30 probes, a second apart, all sent with the screen off
on_phone 'ping -c 30 -W 5 8.8.8.8' | grep -qE ' (2[5-9]|30) received'
check $? "keeps answering with the screen off"
on_phone 'input keyevent KEYCODE_WAKEUP'

n=$(on_phone 'dmesg' | grep -cE 'ipa [0-9a-f]+\.ipa: .*(error|fail|timed out|timeout)')
[ "$n" = 0 ]; check $? "no IPA errors in the kernel log ($n)"

exit $failed
