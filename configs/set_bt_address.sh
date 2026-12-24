#!/vendor/bin/sh
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Give the Bluetooth controller the address the modem keeps for this phone.
# init runs this once the modem answers.

if output=$(/vendor/bin/qmicli -d qrtr://0 --dms-get-mac-address=bt 2>&1); then
    # The modem gives the address with its last byte first
    address=$(echo "$output" |
        /vendor/bin/grep -oE '([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}' |
        /vendor/bin/sed -n '1s/\(..\):\(..\):\(..\):\(..\):\(..\):\(..\)/\6:\5:\4:\3:\2:\1/p')
else
    case "$output" in
        # It answered that it has none
        *"QMI protocol error"*) address= ;;
        # Set nothing, rather than another address than on the last boot
        *) exit 1 ;;
    esac
fi

case "$address" in
    "" | 00:00:00:00:00:00)
        # An address made from the serial number
        exec /vendor/bin/set_bdaddr.sh
        ;;
esac

exec /vendor/bin/hw/bdaddr "$address"
