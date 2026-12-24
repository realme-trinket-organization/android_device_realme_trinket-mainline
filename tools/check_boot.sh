#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check what holds up the boot of a phone that runs Android with root adb.
# Usage: check_boot.sh <serial>
#
# Run it on a fresh boot: the event log keeps a restart only for a while.

export ANDROID_SERIAL=${1:?usage: check_boot.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2
[ "$(on_phone 'getprop sys.boot_completed')" = 1 ]; check $? "Android booted"

# The sensors HAL registers only when it has found this many sensors or its
# time is up, and the system services wait for it
want=$(on_phone 'getprop vendor.sensors.wait_for_sensors')
have=$(on_phone 'ls -d /sys/bus/iio/devices/iio:device* 2>/dev/null | wc -l')
[ "${want:-0}" -le "$have" ]
check $? "sensors HAL waits for no more sensors than there are (waits for ${want:-0}, has $have)"

n=$(on_phone 'logcat -b events -d' | grep -c 'am_anr.*com\.android\.phone')
[ "$n" = 0 ]; check $? "phone process not restarted during the boot ($n ANRs)"

echo "boot completed $(on_phone 'bootstat -p' |
    awk '$1 == "boot_complete" { printf "%.0f", $2 / 1000 }') s after power on"

exit $failed
