#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check Wi-Fi on a running phone: the driver runs the modem's Wi-Fi firmware,
# wlan0 and Android have the phone's own address, and Android can turn it on
# and off, find networks and run a hotspot beside Wi-Fi. Addresses and network
# names are compared or counted, never printed. The screen has to be unlocked.
# With a saved network in range it also joins that and sends data, before,
# beside and after a hotspot.
# Each step waits for Android to report it: stop the script if one never does.
# Usage: check_wifi.sh <serial> [--reboot]
# --reboot first restarts the phone with Wi-Fi on.

export ANDROID_SERIAL=${1:?usage: check_wifi.sh <serial> [--reboot]}
[ -z "${2:-}" ] || [ "$2" = --reboot ] || { echo "unknown option: $2" >&2; exit 2; }

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }
now() { on_phone 'date "+%m-%d %H:%M:%S.%3N"'; }
has_interface() { adb shell 'test -e /sys/class/net/wlan0'; }
is_enabled() { on_phone 'cmd wifi status' | grep -q '^Wifi is enabled'; }
# Wait for a line logged since <time>. adbd logs the command itself.
wait_log() { # <time> <regular expression>
    adb shell "logcat -T '$1' -m 1 -e '$2' 'adbd:S' '*:V'" >/dev/null
}
# Turn Wi-Fi on or off and wait until Android says it has
turn() { # enabled|disabled
    local want=1 since
    [ "$1" = enabled ] && want=0
    is_enabled
    [ $? = $want ] && return 0
    since=$(now)
    on_phone "cmd wifi set-wifi-enabled $1" >/dev/null
    wait_log "$since" 'setting wifi state to: [134]'
    is_enabled
    [ $? = $want ]
}
# Android can call Wi-Fi enabled while a hotspot has taken its interface
has_station() {
    on_phone 'ip link show wlan0; iw dev wlan0 info' |
        awk '/[<,]UP[,>]/ { up = 1 } $1 == "type" { type = $2 } END { exit !(up && type == "managed") }'
}
is_connected() { on_phone 'cmd wifi status' | grep -q '^Wifi is connected'; }
has_saved_network() {
    on_phone 'cmd wifi list-networks' | grep -qE '^[0-9]+ '
}
# Join a saved network and send data over it. Android tries one by itself after
# a scan. Give up after 5 scans, as the network may be out of range.
joins() {
    local since
    # A scan would never report
    has_station || return 1
    for _ in 1 2 3 4 5; do
        is_connected && break
        since=$(now)
        on_phone 'cmd wifi start-scan' >/dev/null
        wait_log "$since" 'Scan results received|Scan failure received'
    done
    is_connected && adb shell 'ping -q -I wlan0 -c 10 -i 0.2 8.8.8.8' >/dev/null
}
# The modem gives the address with its last byte first
modem_address() {
    on_phone 'qmicli -d qrtr://0 --dms-get-mac-address=wlan' |
        grep -oiE '([0-9a-f]{2}:){5}[0-9a-f]{2}' | head -n 1 |
        awk -F: '{ print $6 ":" $5 ":" $4 ":" $3 ":" $2 ":" $1 }' | tr a-f A-F
}

adb root >/dev/null && adb wait-for-device || exit 2
was_on=$(is_enabled && echo 1)
# The state changes and scan results are only logged when verbose
on_phone 'cmd wifi set-verbose-logging enabled' >/dev/null

if [ "${2:-}" = --reboot ]; then
    has_interface && turn enabled || { echo "Wi-Fi does not turn on" >&2; exit 2; }
    boot_id=$(on_phone 'cat /proc/sys/kernel/random/boot_id')
    adb reboot
    adb wait-for-device
    # Only the events buffer: reading every buffer during boot makes the
    # phone app miss its deadline
    exec 3< <(exec adb logcat -b events)
    reader=$!
    grep -m1 -aq 'wm_boot_animation_done' <&3
    kill "$reader"
    adb root >/dev/null && adb wait-for-device || exit 2
    # The old boot's event can satisfy the wait above, so ask the kernel
    [ "$(on_phone 'cat /proc/sys/kernel/random/boot_id')" != "$boot_id" ]
    check $? "the phone restarted"
    # From the start of the log: this may already have happened
    has_interface && ! is_enabled &&
        adb shell "logcat -m 1 -e 'entering ConnectModeState|start failed|Failed to create ClientInterface' 'adbd:S' '*:V'" >/dev/null
    is_enabled
    check $? "Wi-Fi comes back on after a reboot"
fi
since=$(now)

has_interface
check $? "the kernel has wlan0"

adb shell '! dmesg | grep -qE "(invalid path|unable to open) .*wlanmdsp"'
check $? "the modem gets its Wi-Fi firmware"

# Only the driver's own lines: it also looks for firmware files it can do
# without, and ueventd reports each as a failure
adb shell 'dmesg | grep -qE "ath10k_snoc [0-9a-f]+[.]wifi: firmware ver" &&
    ! dmesg | grep -qE "ath10k_snoc [0-9a-f]+[.]wifi: .*([Ff]ailed|could not|crashed)"'
check $? "the driver starts without errors"

# A connection may use an address Android made up for that network
if on_phone 'cmd wifi status' | grep -q '^Wifi is connected'; then
    echo "SKIP the address is the one the modem keeps (connected)"
else
    modem=$(modem_address)
    current=$(on_phone 'cat /sys/class/net/wlan0/address' 2>/dev/null | tr a-f A-F)
    [ -n "$modem" ] && [ "$modem" = "$current" ]
    check $? "the address is the one the modem keeps"
fi

has_interface && turn enabled
check $? "Wi-Fi turns on"

# Android asks the vendor service once and keeps the answer for good
modem=$(modem_address)
factory=$(on_phone 'dumpsys wifi' | sed -n 's/^wifi_sta_factory_mac_address=//p' | tr a-f A-F)
[ -n "$modem" ] && [ "$modem" = "$factory" ]
check $? "Android has the modem's address as the factory one"

networks=0
if has_interface && is_enabled; then
    scan_since=$(now)
    on_phone 'cmd wifi start-scan' >/dev/null
    wait_log "$scan_since" 'Scan results received|Scan failure received'
    networks=$(on_phone 'cmd wifi list-scan-results' |
        grep -ciE '([0-9a-f]{2}:){5}[0-9a-f]{2}')
fi
[ "$networks" -ge 1 ]
check $? "a scan finds networks ($networks)"

if has_saved_network; then
    joins
    check $? "a saved network takes the phone and carries data"
else
    echo "SKIP joining a network (none saved)"
fi

cycles=0
if has_interface; then
    for _ in 1 2 3; do
        turn disabled && turn enabled && cycles=$((cycles + 1))
    done
fi
[ "$cycles" = 3 ]
check $? "Wi-Fi turns off and on again"

hotspot=1
own=1
beside=1
removed=1
if has_interface; then
    name=los-check-$RANDOM
    password=$(head -c 24 /dev/urandom | base64 | tr -dc 'a-zA-Z0-9')
    on_phone "cmd wifi start-softap $name wpa2 $password" |
        grep -q 'SAP is enabled successfully'
    hotspot=$?
    # With the hotspot on an interface of its own, the station keeps wlan0
    ap=$(on_phone 'iw dev' | awk '$1 == "Interface" { i = $2 } $1 == "type" && $2 == "AP" { print i }')
    [ -n "$ap" ] && [ "$ap" != wlan0 ] &&
        [ "$(on_phone "cat /sys/class/net/$ap/address")" != "$(on_phone 'cat /sys/class/net/wlan0/address')" ]
    own=$?
    [ $hotspot = 0 ] && is_enabled && has_station
    beside=$?
fi
check $hotspot "a hotspot starts"
check $own "the hotspot has its own interface and address"
check $beside "Wi-Fi stays on beside the hotspot"
if has_saved_network; then
    joins
    check $? "a saved network carries data beside the hotspot"
fi
if has_interface; then
    ap_since=$(now)
    # The command returns before the interface is gone
    on_phone 'cmd wifi stop-softap' >/dev/null
    [ $hotspot != 0 ] || wait_log "$ap_since" 'Soft AP is stopped'
    [ -n "$ap" ] && [ "$ap" != wlan0 ] && adb shell "! test -e /sys/class/net/$ap" && is_enabled
    removed=$?
fi
check $removed "the hotspot's interface goes with it"
if has_saved_network; then
    joins
    check $? "a saved network carries data after the hotspot"
fi

if on_phone 'cmd wifi status' | grep -q '^Wifi is connected'; then
    echo "SKIP the hotspot leaves the address alone (connected)"
else
    current=$(on_phone 'cat /sys/class/net/wlan0/address' 2>/dev/null | tr a-f A-F)
    [ -n "$modem" ] && [ "$modem" = "$current" ]
    check $? "the hotspot leaves the address alone"
fi

out=$(on_phone 'am start -W -a android.settings.WIFI_SETTINGS')
on_phone 'cmd activity wait-for-broadcast-idle' >/dev/null
crashes=$(on_phone "logcat -b crash -d -T '$since'")
[[ $out == *"Status: ok"* && $crashes != *"com.android.settings"* ]]
check $? "Settings > Wi-Fi opens"
on_phone 'input keyevent KEYCODE_HOME'

[[ ${crashes,,} != *wifi* && $crashes != *"IN SYSTEM PROCESS"* ]]
check $? "no Wi-Fi crash"

# Off first: a hotspot can leave Android thinking Wi-Fi is on when it is not
if has_interface; then
    turn disabled
    [ -z "$was_on" ] || turn enabled
fi
on_phone 'cmd wifi set-verbose-logging disabled' >/dev/null

exit $failed
