#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Check Bluetooth on a running phone: the chip runs its firmware, has the
# phone's own address, and Android can turn it on and off. The address is
# compared, never printed. The screen has to be unlocked.
# Usage: check_bluetooth.sh <serial> [--reboot]
# --reboot first restarts the phone with Bluetooth on, and checks the address
# Android comes up with before anything turns Bluetooth off and on again.

export ANDROID_SERIAL=${1:?usage: check_bluetooth.sh <serial> [--reboot]}
[ -z "${2:-}" ] || [ "$2" = --reboot ] || { echo "unknown option: $2" >&2; exit 2; }

failed=0
check() { # <status> <text>
    if [ "$1" = 0 ]; then echo "PASS $2"; else echo "FAIL $2"; failed=1; fi
}
on_phone() { adb shell "$@" | tr -d '\r'; }
bluetooth() { adb shell cmd bluetooth_manager "$1" >/dev/null 2>&1; }
turn_on() { bluetooth enable && bluetooth wait-for-state:STATE_ON; }
turn_off() { bluetooth disable && bluetooth wait-for-state:STATE_OFF; }
# The modem gives the address with its last byte first
modem_address() {
    on_phone 'qmicli -d qrtr://0 --dms-get-mac-address=bt' |
        grep -oiE '([0-9a-f]{2}:){5}[0-9a-f]{2}' | head -n 1 |
        awk -F: '{ print $6 ":" $5 ":" $4 ":" $3 ":" $2 ":" $1 }' | tr a-f A-F
}

adb root >/dev/null && adb wait-for-device || exit 2
since=$(on_phone 'date "+%m-%d %H:%M:%S.000"')
was_on=$(on_phone 'settings get global bluetooth_on')

if [ "${2:-}" = --reboot ]; then
    turn_on || exit 2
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
    bluetooth wait-for-state:STATE_ON
    check $? "Bluetooth comes back on after a reboot"
    # The running stack's own copy, which dumpsys masks to its last two bytes
    live=$(on_phone 'dumpsys bluetooth_manager' |
        grep -A2 '^BluetoothAdapterProperties' |
        grep -oE 'Address: .*' | tail -c 6 | tr a-f A-F)
    boot_modem=$(modem_address)
    [ -n "$boot_modem" ] && [ "$live" = "${boot_modem: -5}" ]
    check $? "the address is right from the boot"
    since=$(on_phone 'date "+%m-%d %H:%M:%S.000"')
fi

adb shell 'test -e /sys/class/bluetooth/hci0'
check $? "the kernel has a controller"

turn_on
check $? "Bluetooth turns on"

adb shell 'dmesg | grep -q "hci0: QCA setup on UART is completed"'
check $? "the chip runs its firmware"

# A firmware load that fails at boot leaves the chip looking configured,
# with its default address. The line stays in dmesg until it wraps.
adb shell '! dmesg | grep -q "QCA Failed to request file"'
check $? "the firmware is there when the driver first asks"

modem=$(modem_address)
android=$(on_phone 'settings get secure bluetooth_address' | tr a-f A-F)
[ -n "$modem" ] && [ "$modem" = "$android" ]
check $? "the address is the one the modem keeps"

cycles=0
for _ in 1 2 3; do
    turn_off && turn_on && cycles=$((cycles + 1))
done
[ "$cycles" = 3 ]
check $? "Bluetooth turns off and on again"

out=$(on_phone 'am start -W -a android.settings.SOUND_SETTINGS')
on_phone 'cmd activity wait-for-broadcast-idle' >/dev/null
crashes=$(on_phone "logcat -b crash -d -T '$since'")
[[ $out == *"Status: ok"* && $crashes != *"com.android.settings"* ]]
check $? "Settings > Sound opens"
on_phone 'input keyevent KEYCODE_HOME'

[[ ${crashes,,} != *bluetooth* ]]
check $? "no Bluetooth crash"

[ "$was_on" = 1 ] || bluetooth disable

exit $failed
