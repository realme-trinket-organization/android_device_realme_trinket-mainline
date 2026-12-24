#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check that the interconnect driver runs, that every block that is brought up
# asks it for bandwidth, and that the CPU bus monitor follows the traffic.
# Usage: check_bus.sh <serial>
# Needs root adb and debugfs. It wakes the screen and swipes on it.

export ANDROID_SERIAL=${1:?usage: check_bus.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" </dev/null | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2

# Android unmounts debugfs once it has booted
if ! adb shell mountpoint -q /sys/kernel/debug </dev/null; then
    adb shell mount -t debugfs debugfs /sys/kernel/debug </dev/null
    trap 'adb shell umount /sys/kernel/debug </dev/null' EXIT
fi

drivers=/sys/bus/platform/drivers
n=$(on_phone "ls -d $drivers/qnoc-sm6125/*interconnect* 2>/dev/null | wc -l")
[ "$n" = 6 ]
check $? "six interconnect providers run (found $n)"
adb shell "test -e $drivers/qcom-bwmon/1b8e200.pmu" </dev/null
check $? "CPU bus monitor runs"

# The display asks only while the screen is on
on_phone 'input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard
    ping -c 3 127.0.0.1 >/dev/null' >/dev/null

# A node reads INT_MAX or more until every block that uses it has probed
summary=$(on_phone 'cat /sys/kernel/debug/interconnect/interconnect_summary')
peak=$(awk '$1 == "slv_ebi" && NF == 3 { print $3 }' <<<"$summary")
[ -n "$peak" ] && [ "$peak" -lt 2147483647 ]
check $? "every block that asks has probed (RAM request ${peak:-none} kBps)"

for dev in firmware:scm 5900000.gpu 5e00000.display-subsystem 4744000.mmc \
    4784000.mmc 4ef8800.usb 5840000.ipa 4a88000.spi cpu0 cpu4 1b8e200.pmu; do
    grep -qE "^ +$dev " <<<"$summary"
    check $? "$dev has a request"
done

# The largest peak in the summary that a device asks for
asked() { awk -v d="$1" '$1 == d && $4 > m { m = $4 } END { print m + 0 }'; }
for dev in cpu0 cpu4 5e00000.display-subsystem; do
    peak=$(asked "$dev" <<<"$summary")
    [ "$peak" -gt 0 ]
    check $? "$dev asks for more than nothing ($peak kBps)"
done

# The monitor sees traffic when its interrupts rise and, while memory is busy,
# it asks for more than its lowest step
interrupts() {
    on_phone 'cat /proc/interrupts' |
        awk '$NF == "1b8e200.pmu" { for (i = 2; $i ~ /^[0-9]+$/; i++) n += $i } END { print n + 0 }'
}
before=$(interrupts)
peak=$(on_phone 'dd if=/dev/zero of=/dev/null bs=4m count=100000 2>/dev/null &
    load=$!
    ping -c 3 127.0.0.1 >/dev/null
    cat /sys/kernel/debug/interconnect/interconnect_summary
    kill $load' | asked 1b8e200.pmu)
after=$(interrupts)
[ "$after" -gt "$before" ] && [ "$peak" -gt 1600000 ]
check $? "CPU bus monitor follows the traffic (interrupts $before to $after, $peak kBps under load)"

for p in 0 4; do
    [ "$(on_phone "cat /sys/devices/system/cpu/cpufreq/policy$p/scaling_driver 2>/dev/null")" = qcom-cpufreq-hw ]
    check $? "the cluster of policy$p scales its frequency"
done

# A frequency that a CPU table lacks is dropped with a warning at boot
log=$(on_phone 'dmesg')
if grep -q 'Booting Linux' <<<"$log"; then
    ! grep -qE 'failed to update OPP|Voltage update failed' <<<"$log"
    check $? "no CPU frequency was dropped"
else
    echo "SKIP no CPU frequency was dropped (the start of the kernel log is gone)"
fi

on_phone 'input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard
    for i in 1 2 3 4 5; do
        input swipe 360 1200 360 400 200
        input swipe 360 400 360 1200 200
    done' >/dev/null
underrun=$(on_phone 'cat /sys/kernel/debug/dri/5e01000.display-controller/encoder-*/status' |
    grep -o 'underrun: *[0-9]*' | awk '{ sum += $2 } END { if (NR) print sum }')
[ "$underrun" = 0 ]
check $? "the display has no underrun (${underrun:-unknown})"

! on_phone 'dmesg' | grep -qiE 'hangcheck|gpu fault'
check $? "the GPU reports no hang or fault"

if adb shell 'test -b /dev/block/mmcblk1' </dev/null; then
    adb shell 'dd if=/dev/block/mmcblk1 of=/dev/null bs=1m count=32 iflag=direct 2>/dev/null' </dev/null
    check $? "the SD card reads"
else
    echo "SKIP the SD card reads (no card in the slot)"
fi

exit $failed
