#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check configs/set_bt_address.sh on this computer, with a made-up modem: which
# address it hands to the controller for each answer. No phone is needed.
# Usage: check_bt_address.sh

here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d) || exit 2
trap 'rm -rf -- "$work"' EXIT

# The script with its programs taken from the work directory
sed "s#/vendor/bin/hw/#$work/#g; s#/vendor/bin/sh#/bin/sh#; s#/vendor/bin/#$work/#g" \
    "$here/../configs/set_bt_address.sh" >"$work/script" || exit 2
ln -s "$(command -v grep)" "$(command -v sed)" "$work/"
printf '#!/bin/sh\necho "bdaddr $1" >>%s\n' "$work/calls" >"$work/bdaddr"
printf '#!/bin/sh\necho "serial number" >>%s\n' "$work/calls" >"$work/set_bdaddr.sh"
chmod +x "$work/bdaddr" "$work/set_bdaddr.sh"

failed=0
check() { # <text> <qmicli exit code> <qmicli output> <expected call>
    printf '#!/bin/sh\ncat <<EOF\n%s\nEOF\nexit %s\n' "$3" "$2" >"$work/qmicli"
    chmod +x "$work/qmicli"
    : >"$work/calls"
    sh "$work/script" >/dev/null 2>&1
    if [ "$(cat "$work/calls")" = "$4" ]; then
        echo "PASS $1"
    else
        echo "FAIL $1: got '$(cat "$work/calls")'"
        failed=1
    fi
}

answer() { printf "[qrtr://0] MAC address read:\n\tSize: '6' bytes\n\tContents:\n\t\t%s" "$1"; }

check "the modem's address, last byte first" 0 "$(answer 06:05:04:03:02:01)" \
    "bdaddr 01:02:03:04:05:06"
check "an address of zeros is none" 0 "$(answer 00:00:00:00:00:00)" "serial number"
check "a modem without an address" 1 \
    "error: couldn't get MAC address: QMI protocol error (16): 'NotProvisioned'" \
    "serial number"
check "a modem that does not answer sets nothing" 1 \
    "error: couldn't open the QmiDevice: Transaction timed out" ""

exit $failed
