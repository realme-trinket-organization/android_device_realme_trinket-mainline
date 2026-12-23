#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check the modem of a phone that runs Android with root adb, and that the
# modem's storage partitions are unchanged.
# Usage: check_modem.sh <serial> <sha256 list>
#
# The list holds sha256sum lines for modemst1.img, modemst2.img, fsg.img and
# fsc.img, made from the partitions before the modem ran for the first time.
# The modem's storage holds the IMEI and the radio calibration: keep the images
# and the list private.

export ANDROID_SERIAL=${1:?usage: check_modem.sh <serial> <sha256 list>}
list=${2:?usage: check_modem.sh <serial> <sha256 list>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { timeout 60 adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && timeout 60 adb wait-for-device || exit 2

# A modem that crashes does so within the first minutes
up=$(on_phone 'cut -d. -f1 /proc/uptime')
if [ "${up:-0}" -lt 300 ]; then
    echo "waiting until the phone has been up for 5 minutes"
    sleep $((300 - ${up:-0}))
fi

[ "$(on_phone 'getprop sys.boot_completed')" = 1 ]; check $? "Android booted"
starts=$(on_phone 'getprop sys.system_server.start_count')
[ "$starts" = 1 ]; check $? "system_server started once (got: $starts)"

# The modem, found by its address
modem=$(on_phone 'for r in /sys/class/remoteproc/remoteproc*; do
    case $(readlink -f $r/device) in */6080000.remoteproc) echo $r ;; esac; done')
[ -n "$modem" ]; check $? "modem present"
if [ -n "$modem" ]; then
    state=$(on_phone "cat $modem/state")
    [ "$state" = running ]; check $? "modem running (got: $state)"
fi

for service in rmtfs tqftpserv pd-mapper; do
    [ "$(on_phone "getprop init.svc.vendor.$service")" = running ]; check $? "$service running"
done
# The file server must never write the modem's storage
on_phone 'ps -A -o ARGS' | grep -E '(^|/)rmtfs ' | grep -qE ' -r( |$)'
check $? "rmtfs is read-only"

# Device management and network access, the services the radio HAL uses
services=$(on_phone 'timeout 20 qrtr-lookup' | awk '$1 == 2 || $1 == 3 { seen[$1] = 1 } END { print length(seen) }')
[ "$services" = 2 ]; check $? "modem services DMS and NAS ($services of 2)"

n=$(on_phone "dmesg | grep -ciE 'remoteproc.*(crash|fatal)'")
[ "$n" = 0 ]; check $? "no processor crash ($n)"

for part in modemst1 modemst2 fsg fsc; do
    want=$(awk -v f="$part.img" '$2 == f || $2 == "*" f { print $1 }' "$list")
    got=$(on_phone "sha256sum /dev/block/by-name/$part" | cut -d' ' -f1)
    [ -n "$want" ] && [ "$want" = "$got" ]; check $? "$part unchanged"
done

exit $failed
