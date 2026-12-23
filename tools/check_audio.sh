#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check the audio of a phone that runs Android with root adb.
# Usage: check_audio.sh <serial>

export ANDROID_SERIAL=${1:?usage: check_audio.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { timeout 30 adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && timeout 60 adb wait-for-device || exit 2

# A service that waits for the DSP can stall the boot, and Android's watchdog
# then restarts it over and over.
booted=$(on_phone 'getprop sys.boot_completed')
[ "$booted" = 1 ]; check $? "Android booted"
starts=$(on_phone 'getprop sys.system_server.start_count')
[ "$starts" = 1 ]; check $? "system_server started once (got: $starts)"

# The audio DSP, found by its address
dsp=$(on_phone 'for r in /sys/class/remoteproc/remoteproc*; do
    case $(readlink -f $r/device) in */ab00000.remoteproc) echo $r ;; esac; done')
[ -n "$dsp" ]; check $? "audio DSP present"
[ -n "$dsp" ] || exit 1

state=$(on_phone "cat $dsp/state")
[ "$state" = running ]; check $? "audio DSP running (got: $state)"
[ "$(on_phone 'getprop init.svc.vendor.pd-mapper')" = running ]; check $? "pd-mapper running"

# The services of the DSP: core, front end, stream and device manager
services=$(on_phone 'ls -d /sys/bus/aprbus/devices/*/driver 2>/dev/null | wc -l')
[ "$services" = 4 ]; check $? "audio services with a driver ($services of 4)"

n=$(on_phone "dmesg | grep -ciE 'remoteproc.*(crash|fatal)'")
[ "$n" = 0 ]; check $? "no DSP crash ($n)"

exit $failed
