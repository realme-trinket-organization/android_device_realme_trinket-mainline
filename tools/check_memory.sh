#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check that RAM stays fast while the modem changes networks, as it does when a
# call without VoLTE arrives. Moves the first SIM to 2G and back.
# Usage: check_memory.sh <serial>
# Needs root adb and a SIM in the first slot, registered on LTE.

export ANDROID_SERIAL=${1:?usage: check_memory.sh <serial>}

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }
allowed() { on_phone 'cmd phone get-allowed-network-types-for-users -s 0'; }

adb root >/dev/null && adb wait-for-device || exit 2

[[ $(on_phone 'getprop gsm.network.type') == LTE* ]]
check $? "first SIM is on LTE"
[ "$failed" = 0 ] || exit 1

# The command prints names and takes a binary mask, in this order from bit 0
names=(GPRS EDGE UMTS CDMA EVDO_0 EVDO_A 1xRTT HSDPA HSUPA HSPA IDEN EVDO_B
    LTE eHRPD HSPA+ GSM TD_SCDMA IWLAN LTE_CA NR)
before=$(allowed)
mask=
for name in "${names[@]}"; do
    if [[ "|$before|" == *"|$name|"* ]]; then mask=1$mask; else mask=0$mask; fi
done
gsm=1000000000000011

# Each dd line is one reading. It runs for as long as the pings take
readings=$(on_phone "
    net() { cmd phone set-allowed-network-types-for-users -s 0 \$1 >/dev/null; }
    trap 'net $mask' EXIT
    read_for() { # <name> <seconds>
        ping -c \$2 127.0.0.1 >/dev/null & p=\$!
        while [ -d /proc/\$p ]; do
            echo \$1 \$(dd if=/dev/zero of=/dev/null bs=8m count=32 2>&1 | tail -n 1)
        done
    }
    read_for before 5
    net $gsm
    read_for to-2g 20
    net $mask
    read_for back 20
")

[ "$(allowed)" = "$before" ]; check $? "network types restored"

# MB/s of every reading: the usual one before, the slowest during each change
speeds() { awk -v n="$1" '$1 == n && $2 > 0 { print int($2 / $(NF - 3) / 1e6) }' <<<"$readings" | sort -n; }
usual=$(speeds before | awk '{ v[NR] = $1 } END { print v[int((NR + 1) / 2)] + 0 }')
for change in to-2g back; do
    slowest=$(speeds $change | head -n 1)
    [ "${slowest:-0}" -gt $((usual / 4)) ]
    check $? "RAM stays fast going $change (slowest ${slowest:-none} MB/s, usually $usual)"
done

exit $failed
