#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check that both SIMs can hold their IMS connection at the same time: most
# carriers name it "ims", and the modem allows one connection of a name.
# Usage: check_dual_ims.sh <serial> [SIM that asks first: 2 (default) or 1]
# Needs a SIM with an IMS APN in each slot. Asks for the connection even
# where the network offers no voice over LTE, and removes that (with every
# other carrier config override) afterwards. The IMS stack drops such a
# connection again after a while.

export ANDROID_SERIAL=${1:?usage: check_dual_ims.sh <serial> [first SIM]}
first=${2:-2}
KEY=ims.ims_pdn_enabled_in_no_vops_support_int_array

on_phone() { adb shell "$@" | tr -d '\r'; }

# The IMS link of a SIM, nothing if it is down. SIM 1 has rmnet_data0 to 3,
# SIM 2 rmnet_data4 to 7
ims_link() { # <first link number>
    local link
    link=$(on_phone 'logcat -b all -d -s qmiril' |
        grep -oE "data call up: rmnet_data[$1-$(($1 + 3))] .*\(IMS" |
        tail -n 1 | grep -oE 'rmnet_data[0-9]+')
    # a link that is down keeps its link-local address
    [ -n "$link" ] && on_phone "ip addr show $link" |
        grep -qE 'inet |inet6 .* scope global' && echo "$link"
}

# Ask for a SIM's IMS connection and wait for the radio HAL's answer
ask() { # <slot> <first link number>
    local since
    [ -n "$(ims_link "$2")" ] && return
    since=$(on_phone 'date +"%m-%d %H:%M:%S.%3N"')
    on_phone "cmd phone cc set-value -s $1 $KEY 0 1" >/dev/null
    adb shell "logcat -b all -T '$since' -m 1 -s qmiril -e 'data call up: rmnet_data[$2-$(($2 + 3))] .*\(IMS|setupDataCall .*: start_network'" >/dev/null
}

adb root >/dev/null && adb wait-for-device || exit 2

# The second SIM asks while the first one holds its connection
if [ "$first" = 1 ]; then
    ask 0 0
    ask 1 4
else
    ask 1 4
    ask 0 0
fi
one=$(ims_link 0)
two=$(ims_link 4)
on_phone 'cmd phone cc clear-values -s 0; cmd phone cc clear-values -s 1' >/dev/null

failed=0
for sim in "1 $one" "2 $two"; do
    read -r n link <<<"$sim"
    if [ -n "$link" ]; then
        echo "PASS SIM $n has its IMS connection ($link)"
    else
        echo "FAIL SIM $n has no IMS connection"
        failed=1
    fi
done
exit $failed
