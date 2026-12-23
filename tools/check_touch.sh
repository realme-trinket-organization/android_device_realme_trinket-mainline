#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check the touchscreen of a phone that runs Android with root adb.
# Usage: check_touch.sh <serial> [--cycle <count>] [--events]

export ANDROID_SERIAL=${1:?usage: check_touch.sh <serial> [--cycle <count>] [--events]}
shift
cycles=0
events=
while [ $# -gt 0 ]; do
    case $1 in
        --cycle) cycles=${2:?count}; shift 2 ;;
        --events) events=1; shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { timeout 30 adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && timeout 60 adb wait-for-device || exit 2

node=$(on_phone 'for d in /sys/class/input/event*; do
    [ "$(cat $d/device/name)" = "Novatek NT36XXX Touchscreen" ] && echo /dev/input/${d##*/}; done')
dev=$(on_phone 'ls /sys/bus/spi/drivers/nt36xxx-spi 2>/dev/null' | grep '^spi')
[ -n "$node" ]; check $? "input device"
[ -n "$node" ] || exit 1

range=$(on_phone "getevent -p $node" | grep -E '(0035|0036) +:' | grep -o 'max [0-9]*' | awk '{printf "%s ", $2}')
[ "$range" = "719 1599 " ]; check $? "range 720x1600 (got: $range)"

last_load() { on_phone "dmesg | grep '$dev: Touch IC fw loaded ok' | tail -n 1"; }
irqs() { on_phone "grep -w '$dev' /proc/interrupts" | awk '{ s = 0; for (i = 2; i <= 9; i++) s += $i; print s }'; }
idle_irqs() { # <text>
    a=$(irqs); sleep 3; b=$(irqs)
    [ -n "$a" ] && [ $((b - a)) -lt 20 ]; check $? "$1: $((b - a)) interrupts in 3 s without a touch"
}

before=$(last_load)
[ -n "$before" ]; check $? "firmware loaded"
if [ "$cycles" -gt 0 ]; then
    on_phone 'input keyevent KEYCODE_SLEEP'; sleep 2
    idle_irqs "screen off"
    for _ in $(seq 2 "$cycles"); do
        on_phone 'input keyevent KEYCODE_WAKEUP'; sleep 1
        on_phone 'input keyevent KEYCODE_SLEEP'; sleep 1
    done
    # an upload of an earlier cycle does not count
    before=$(last_load)
    on_phone 'input keyevent KEYCODE_WAKEUP'
    sleep 6
    [ "$(last_load)" != "$before" ]; check $? "firmware loaded after the last screen on"
fi
idle_irqs "screen on"
n=$(on_phone "dmesg | grep '$dev:' | grep -ciE 'fail|error| err|broken|cannot|can.t'")
[ "$n" = 0 ]; check $? "no errors from the driver ($n)"

if [ -n "$events" ]; then
    echo "touch and drag on the screen now"
    n=$(timeout 30 adb shell getevent -lc 40 "$node" | grep -c ABS_MT_POSITION)
    [ "$n" -gt 0 ]; check $? "touch events ($n positions)"
fi
exit $failed
