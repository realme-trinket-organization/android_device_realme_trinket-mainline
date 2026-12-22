# realme 5 series on a mainline-style kernel

One tree for realme 5 (RMX1911), 5s (RMX1925), 5i (RMX2030) and 5 NFC
(RMX1927), all Snapdragon 665 (SM6125). Kernel: Android common kernel 6.18.

Work in progress. Recovery and fastbootd start; no Android build has been
booted yet.

## Rescue

Never write the bootloader partitions, `modem`, `dsp`, `bluetooth`, `persist`,
`modemst1`, `modemst2`, `fsg`, `fsc` or the partition table.

Before testing, save `boot`, `recovery`, `dtbo` and `vbmeta` of the phone, and
check that the saved recovery starts. To undo a test:

1. Enter fastboot: `adb reboot bootloader`.
2. `fastboot flash recovery <saved recovery.img>`
3. `fastboot reboot`

The test recovery from `tools/make_test_recovery.sh` does not touch `boot`,
so the installed Android still starts.

The recovery of the Android build is different. The first time it starts, it
enables the `casefold` and `verity` features on `userdata`. A 4.14 ROM then
can not mount `/data` and stays at its boot animation. `tune2fs` can not take
`verity` off again, so going back to such a ROM means formatting `userdata`.

## Bootloader

- There is no `fastboot boot`. Flash the image to `recovery`, then run
  `adb reboot recovery`.
- An image it does not like ends in fastboot after about one second.
- It passes on only the first 511 characters of the command line in the boot
  image header, and drops the rest without a message.
- The device tree and the overlay need `oppo,dtsi_no` with the project number
  of the phone. A list is fine.
- The overlay must use at least one label of the main device tree. dtc and
  newer versions of libufdt do not need that.

`tools/check_dt.py` checks both device tree rules.

## Stage 1 results

Recovery of the Android build on a RMX2030, 2026-12-22:

| Check | Result |
|---|---|
| Screen | menu shows with the right colours |
| Keys | volume keys move the right way, power selects |
| adb | works as root after Advanced > Enable ADB |
| Command line | 483 of 511 characters, all of it arrives |
| fastbootd | starts; super partition `system`, 5114429440 and 1452277760 bytes |

Test recovery on a RMX2030 with 4 GB of RAM, 2026-12-22:

| Check | Result |
|---|---|
| Kernel | 6.18.68, starts, adb after about 25 s |
| Stock overlay | not applied |
| Command line | 1134 of 2048 characters, complete |
| eMMC | `/sys/devices/platform/soc@0/4744000.mmc`, HS200, command queue on |
| Partitions | 67, all links in `by-name` |
| USB | `4e00000.usb`, adb works |
| RAM, CPU | 3613428 kB, 8 cores |
| Screen | kernel text scrolls on the screen. The TWRP program aborts right after it opens the screen device, so there is no menu |
| Keys | drivers start, not pressed yet |
| Crash | restarts by itself after 30 s, console log readable from Android |

Known issues:

- The crash log has bit errors. The console part is readable, the compressed
  `dmesg` record is not.
- Kernel warnings at start: `gcc_camss_vfe_tsctr_clk` and
  `gcc_gpu_memnoc_gfx_clk` stuck at off, and two about debugfs in the
  interconnect code.
- No temperature sensors and no charging control yet. Keep tests short and
  attended.
