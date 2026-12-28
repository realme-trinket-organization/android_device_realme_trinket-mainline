# realme 5 series on a mainline-style kernel

One tree for realme 5 (RMX1911), 5s (RMX1925), 5i (RMX2030) and 5 NFC
(RMX1927), all Snapdragon 665 (SM6125). Kernel: Android common kernel 6.18.

Work in progress. Android boots, and the screen, touch, sound, modem,
Bluetooth and Wi-Fi work. `/data` is not encrypted: do not use it with real
accounts.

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

## Touchscreen

Touch is enabled on the two `nt36525b` panels. It works on `hlt_boe_gg3` and
is not tested on `hlt_boe`. The Ilitek and the other panels have no touch
yet: their touchscreen node stays disabled.

The controller has no flash. The driver loads the firmware of the panel from
`/vendor/firmware/tp` at start and uploads it again each time the screen
turns on.

`tools/check_touch.sh <serial>` checks the driver on a running phone. With
`--cycle <count>` it turns the screen off and on first, and with `--events`
it asks for touches.

Removing the driver module and loading it again often does not find the
controller. Restart the phone instead.

## Memory speed

RAM and the buses run as fast as the kernel is asked to
(`INTERCONNECT_QCOM_SM6125`). These ask:

- the display, the GPU, eMMC, the SD card, USB, IPA, SCM and SPI, for their
  own traffic
- each CPU cluster, for a lowest RAM frequency that follows its own frequency
- a monitor of the traffic between the CPUs and RAM (`QCOM_ICC_BWMON`)

The CPU floors, the monitor's steps and the GPU's figures are those of
msm-4.14 with LPDDR4X. The others follow the mainline drivers and the SM6115
device tree. A part that is brought up without asking gets only what the
others and the modem ask for.

- `tools/check_bus.sh <serial>` checks that the drivers run, that each of
  these asks, and that the monitor follows the traffic.
- `tools/check_memory.sh <serial>` checks that RAM stays fast while the modem
  changes networks, and that the kernel asks for less at idle.

Camera, video decoding and UFS are not brought up and ask for nothing. The
latency monitor of msm-4.14 is not ported.

## Audio DSP and modem

Both run the stock firmware from the modem partition, reached through the link
`/vendor/firmware/qcom/sm6125/realme/trinket/image`.

The sound card drives the earpiece, the speaker and the built-in mic, through the
ALSA UCM profile in `configs/audio/ucm/`. Call audio stays in the DSP, between
the modem and the same ports, through the kernel's `CS-Voice` PCM. Calls on the
first SIM, and incoming calls on the second, are heard in both directions; an
outgoing call on the second SIM is not tried. The headset is not done. The second
mic, if the phone has one, is not routed: the stock system does not use it
either.

The DSP has a voice session per SIM. The radio layer names a call's session in
`vendor.qmiril.call_vsid` when the call is dialed or starts to ring, and init
turns the sound card's `Voice Subscription` switch to it.
`tools/check_voice_switch.sh <serial>` checks the switch without a call, and
`tools/check_call.sh <serial>` checks an incoming one.

With both SIMs on 4G, a call to the first SIM can get a busy tone while the
phone does not ring at all. Seen with a Tri SIM first and a by.U SIM second,
with mobile data on or off. Tri rang with by.U taken out, with Tri limited to 2G,
or with by.U limited to 2G. The last one keeps 4G on the data SIM, at the cost of
4G on the other one (a 4G-only network such as Smartfren can not be used that
way):

```
adb shell cmd phone set-allowed-network-types-for-users -s 1 1000000000000011
```

Why is not known. While limited like that, the second SIM is still reported as on
4G, without a network name.

Turning a SIM off in Settings does nothing: the radio layer accepts the request
and ignores it.

The radio layer in `radio/` is cherry-picked from the OnePlus 2 port,
`msm8994-mainline/android_device_oneplus_oneplus2_mainline`. It talks QMI to the
modem over QRTR.

The modem gets its storage from `rmtfs`, which only ever reads `modemst1`,
`modemst2`, `fsg` and `fsc`. The first time the modem opens one, `rmtfs -C`
copies it to `/metadata/vendor_rmtfs`, and from then on the modem reads and
writes the copy, so its settings last across a reboot. Never let it write the
partitions: they hold the IMEI and the radio calibration, and so do the copies.
Deleting that directory and rebooting goes back to what the partitions hold, as
does a factory reset. Another system that writes the partitions leaves the
copies as they were.

The modem also asks for `/oppo/oem_partion`, the NV data of the board, and has
no IMEI without it. `oppo_nv/` puts it together at boot from the phone's own
`oppodycnvbk`, `oppostanvbk` and `opporeserve1`, and `rmtfs` serves it
read-only. It knows projects 19631, 19632 and 19743. Only a 19743 unit
provisioned for Indonesia was tried.

Serving that file needs `rmtfs -F`, and the copies `rmtfs -C`, which upstream
does not have. Take `hardware/mainline/qcom` from branch `bringup/sm6125` of
`realme-trinket-organization/android_hardware_mainline_qcom`. With the upstream
repository `rmtfs` does not start, and the modem gets no storage.

Sensors are off. They need `hexagonrpcd`, and without it the `libssc` backend
holds up the boot until the watchdog restarts Android, so
`vendor.sensors.backends` leaves it out.

`tools/check_audio.sh <serial>` checks the DSP on a running phone, and
`tools/check_modem.sh <serial> <sha256 list>` the modem and its storage.
`tools/check_radio.sh <serial> [SIMs]` checks the radio layer.

### VoLTE does not work yet

Android has its IMS stack and carrier settings, checked with
`tools/check_ims.sh <serial> [slots] [calls]`, but no SIM registers. Tried with
a by.U SIM (Telkomsel's network) and an Indosat SIM, neither of which had VoLTE
on the phone's stock system. Smartfren, which has its own profile in the
firmware, was not tried: there was no SIM.

- Both networks report no voice over LTE, so Android sets up no IMS connection.
  With the `oppo_exp/malay/volte/celcom` modem profile the modem asked by.U for
  voice over LTE and was offered none. The modem otherwise runs `common/row`,
  which asks for circuit-switched voice only.
- Made to set the connection up anyway, both networks grant an IPv4 `ims`
  connection, and by.U refuses an IPv6 one. Neither puts a P-CSCF address in
  it, the SIMs have no ISIM to take one from, and
  `pcscf.ims.mnc010.mcc510.3gppnetwork.org` does not resolve on by.U, so there
  is no server to register with. No P-CSCF has reached the radio HAL yet: treat
  its query for one as untested.
- [Telkomsel's VoLTE page](https://www.telkomsel.com/volte) names its prepaid
  and Halo customers, not by.U, asks for VoLTE to be activated on the number,
  and lists no realme 5, 5i or 5s.

The modem allows one connection of an APN name across both SIMs, ignoring
case: a second one fails with "call already present". Both carriers name theirs
`ims`. The radio HAL then asks again with the full name, which adds the SIM's
home network (`ims.mnc010.mcc510.gprs`), and by.U's and Indosat's networks
accept that. `tools/check_dual_ims.sh <serial> [1|2]` checks that both SIMs get
their connection, the named one first.

For a test, this lifts the block on the first SIM until the next reboot:

```
adb shell cmd phone cc set-value -s 0 ims.ims_pdn_enabled_in_no_vops_support_int_array 0 1
```

To switch profiles, name one that `--pdc-list-configs=software` shows by the
SHA-1 of its `mcfg_sw.mbn`, as colon separated bytes:

```
adb shell qmicli -d qrtr://0 --pdc-activate-config=software,<id>
adb shell qmicli -d qrtr://0 --dms-set-operating-mode=shutting-down
```

The modem saves the choice as it powers down, then crashes, and the phone
reboots with the new profile. Restarting the modem alone does not work here.

### Mobile data is lost after a reconnect

Apps reach the network only through per-app routing rules, which Connectivity
adds for the first data network after boot, some seconds after it connects. A
later network gets none (`ip rule` has no `uidrange` entry for it), and `ping`
reports "Network is unreachable" until the next boot. Turning data off and on is
enough to see it. The cause is not known; it was there before the VoLTE work.

`tools/check_data.sh` needs a default data SIM, set before the boot, and fails
if it runs before the rules are in.

## Bluetooth

The WCN3990 is on UART9 and uses the kernel's `hci_qca` driver with the AOSP
HAL. Its firmware is read from the phone's `bluetooth` partition, mounted
read-only at `/vendor/bt_firmware`. The driver only looks for a missing
address once it has that firmware, so `modules.blocklist` stops `ueventd` from
loading it and init loads it after the mount.

The controller has no address of its own. The modem keeps the phone's factory
address, and `set_bt_address.sh` hands it to `bdaddr` once the radio HAL says
the modem answers. When the modem has none, the address is made from the serial
number. `tools/check_bt_address.sh` checks that script without a phone, and
`tools/check_bluetooth.sh <serial>` checks Bluetooth on a running one.

Calls through a Bluetooth headset are not done: the call audio stays in the
audio DSP.

## Wi-Fi

The WCN3990 again, driven by `ath10k_snoc`. Its firmware runs on the modem,
which reads it from the modem partition through `tqftpserv`. The board data is
the phone's own `bdwlan.bin` there, linked into the vendor firmware directory.
linux-firmware's generic `board-2.bin` is not installed: the driver would take
it first.

`tqftpserv` needs a commit to find that firmware. It is on the branch of
`hardware/mainline/qcom` that the modem needs too. Without it there is no
`wlan0`.

The firmware gives the driver no address. `set_wlan_address`, in
`hardware/mainline/qcom`, asks the modem for the phone's own once it answers.
It sets it as soon as `wlan0` exists, and publishes it for the Wi-Fi HAL.

The HAL is the one all mainline devices can use,
`hardware/mainline/common/interfaces/wifi/mainline`. Until upstream has it, take
`hardware/mainline/common` and `device/mainline/common` from branch
`bringup/sm6125` of `realme-trinket-organization` too. The build fails without
them.

A hotspot runs beside Wi-Fi, on `wlan1`. Both share one radio, so each is slower
while the other is busy, more so on different channels. Wi-Fi Direct is not set
up.

`tools/check_wifi.sh <serial>` checks Wi-Fi on a running phone. It prints no
address and no network name.

## Stage 1 results

Android on a RMX2030, 2026-12-22:

| Check | Result |
|---|---|
| Boot | `sys.boot_completed` about 90 s after a restart, `system_server` starts once |
| Partitions | all mounted; `/vendor/firmware_mnt` and `/vendor/dsp` read-only |
| Super | block devices `system` and `vendor`, seven partitions |
| `skip_initramfs` | the bootloader passes it, this kernel ignores it |
| CPU | 1.80 GHz (little) and 2.01 GHz (big) measured |
| Temperature | 80 degrees with 8 busy cores for 11 s |
| Swap | zram, 1.7 GB |
| Restarts in a row | 30 of 30 without an early reset on 2026-12-23. With a reset for the display block, most restarts had at least one |
| Cable plugged in while off | not tested |
| Ten minutes idle | skipped |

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

Panels:

The phones have panels of several makers. The bootloader names the panel in
`msm_drm.dsi_display0=`, and the kernel picks the timings and commands by that
name (`panel-realme-trinket.c`):

| Name | Screen | Tested |
|------|--------|--------|
| `dsi_nt36525b_hlt_boe_gg3_video_display` | 720x1600 | yes |
| `dsi_nt36525b_hlt_boe_video_display` | 720x1600 | no |
| `dsi_ili9881h_truly_auo_video_display` | 720x1600 | no |
| `dsi_ili9881h_truly_auo_gg3_video_display` | 720x1600 | no |
| `dsi_ili9881h_innolux_inx_video_display` | 720x1600 | no |
| `dsi_oppo19631_ili9881_auo_vid_display` | 720x1600 | no |
| `dsi_ili9881h_truly_video_display` | 720x1520 | no |
| `dsi_hx83102d_auo_video_display` | 720x1520 | no |

With any other name the kernel sends nothing to the panel and logs
`realme-trinket-panel: unknown panel`. The image of the bootloader stays on
the screen, Android has no display then. Report the name from that line.

Known issues:

- Apps draw with OpenGL ES. Adreno 610 only has Vulkan 1.0 in Mesa, and Android
  needs 1.1 for that.
- The crash log has bit errors. The console part is readable, the compressed
  `dmesg` record is not.
- Kernel warnings at start: two about debugfs in the interconnect code.
- No charging control yet. Keep tests short and attended.
- When the kernel takes the screen over from the bootloader, the picture
  flickers until the screen is switched off and on. Recovery does that as it
  starts. The screen of the offline charger may flicker too, not tested.
