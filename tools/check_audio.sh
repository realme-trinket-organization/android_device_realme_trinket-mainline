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
on_phone() { adb shell "$@" | tr -d '\r'; }

adb root >/dev/null && adb wait-for-device || exit 2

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

# The services of the DSP: core, front end, stream and device manager for audio,
# and MVM, CVS and CVP for voice calls
services=$(on_phone 'ls -d /sys/bus/aprbus/devices/*/driver 2>/dev/null | wc -l')
[ "$services" = 7 ]; check $? "audio services with a driver ($services of 7)"

# Android does not mount debugfs on its own
on_phone 'mountpoint -q /sys/kernel/debug || mount -t debugfs debugfs /sys/kernel/debug'

# The sound card, and nothing of it still waiting for a supplier
on_phone 'cat /proc/asound/cards' | grep -q 'realme-trinket'
check $? "sound card"
n=$(on_phone 'grep -ciE "sound|codec|amplifier" /sys/kernel/debug/devices_deferred')
[ "$n" = 0 ]; check $? "no audio device deferred ($n)"

# The card appears late in the boot, and the HAL has to take it with its profile
n=$(on_phone 'dumpsys android.hardware.audio.core.IModule/default' |
    grep -cE '"(Speaker|Earpiece|Built-In Mic)".*ucm=')
[ "$n" = 3 ]; check $? "audio HAL drives speaker, earpiece and mic ($n of 3)"

# Calls need a PCM with "voice" in its name in both directions. The HAL then
# offers the telephony device ports, and the profile connects the DSP's voice
# path to the codec
on_phone 'cat /proc/asound/pcm' | grep -i 'voice' | grep 'playback' | grep -q 'capture'
check $? "voice call PCM"
n=$(on_phone 'dumpsys media.audio_policy' | grep -cE 'Telephony (Rx|Tx)')
[ "$n" -ge 2 ]; check $? "audio policy has the telephony ports ($n)"
routes=0
for widget in 'RX_CODEC_DMA_RX_0 Voice Mixer' 'CS-Voice Capture Mixer'; do
    on_phone "cat /sys/kernel/debug/asoc/realme-trinket/*/dapm/'$widget'" 2>/dev/null |
        grep -q '^ in ' && routes=$((routes + 1))
done
[ "$routes" = 2 ]; check $? "voice routes set by the profile ($routes of 2)"

# Call mode without a call sets the DSP's voice processor up the way a call
# does, so trace that. It takes the ports it finds running, and as the vendor's
# driver does, it is told their channels and then commits to them (command
# 0x13198)
refused() { on_phone 'dmesg | grep -cE "q6(voice|cvp|cvs|mvm).*command 0x[0-9a-f]+ failed"'; }
before=$(refused)
read -r calls early committed < <(on_phone 'T=/sys/kernel/tracing
    echo "p:check/port q6afe_port_start" >>$T/kprobe_events
    echo "p:check/stop q6afe_port_stop" >>$T/kprobe_events
    echo "p:check/cvp q6cvp_session_create" >>$T/kprobe_events
    echo "p:check/cmd apr_send_pkt op=pkt->hdr.opcode:x32" >>$T/kprobe_events
    mkdir $T/instances/check
    echo 1 >$T/instances/check/events/check/enable
    service call media.audio_policy 5 i32 2 i32 0 >/dev/null
    service call media.audio_policy 5 i32 0 i32 0 >/dev/null
    awk "/ port: / { ports++ }
         / stop: / { ports-- }
         / cvp: / { calls++; if (ports < 2) early++ }
         / cmd: .*op=0x13198/ { committed++ }
         END { print calls + 0, early + 0, committed + 0 }" $T/instances/check/trace
    echo 0 >$T/instances/check/events/check/enable
    rmdir $T/instances/check
    for e in port stop cvp cmd; do echo "-:check/$e" >>$T/kprobe_events; done')
[ "${calls:-0}" -ge 1 ] && [ "$early" = 0 ]
check $? "a call starts after both its ports ($early of $calls too early)"
[ "${calls:-0}" -ge 1 ] && [ "$committed" = "$calls" ]
check $? "the voice processor is told its ports ($committed of $calls calls)"
n=$(($(refused) - before))
[ "$n" = 0 ]; check $? "the DSP takes every voice command ($n refused)"

# The speaker amplifier must be off while nothing plays
state=$(on_phone 'cat "/sys/kernel/debug/asoc/realme-trinket/audio-amplifier/dapm/SpkrAmp DRV"' 2>/dev/null |
    head -n 1)
[[ $state == *Off* ]]; check $? "speaker amplifier off when idle (got: ${state:-no amplifier})"

n=$(on_phone "dmesg | grep -ciE 'remoteproc.*(crash|fatal)'")
[ "$n" = 0 ]; check $? "no DSP crash ($n)"

# Sound has to come out. With the profile's own settings, play a tone on each
# output and look for it in what the built-in mic records. Needs a quiet room
work=$(mktemp -d)
trap 'rm -rf "$work"; on_phone "rm -rf /data/local/tmp/check_audio"' EXIT
on_phone 'cat /vendor/etc/alsa/ucm2/conf.d/sm6125/HiFi.conf' >"$work/HiFi.conf"
python3 -I - "$work" <<'EOF'
import math, re, struct, sys, wave

work = sys.argv[1]
sequences, pcm, section, kind = {}, {}, None, None
for line in map(str.strip, open(f"{work}/HiFi.conf")):
    if m := re.match(r'Section(?:Verb|Device\."(.+)")', line):
        section = m[1] or "verb"
    elif m := re.match(r"(Enable|Disable)Sequence", line):
        kind = m[1]
    elif m := re.match(r"""cset "name='(.+)' (.+)"$""", line):
        sequences.setdefault((section, kind), []).append(m.groups())
    elif m := re.match(r'(?:Playback|Capture)PCM ".*,(\d+)"', line):
        pcm[section] = m[1]

def apply(device, kind="Enable"):
    return [f"tinymix2 -D 0 set '{name}' '{value}' >/dev/null"
            for name, value in sequences.get((device, kind), [])]

def record(name):
    return (f"tinycap2 {name}.wav -D 0 -d {pcm['Mic']} -c 1 -r 48000 -b 16"
            " -t 1 >/dev/null")

controls = sorted({name for s in sequences.values() for name, _ in s})
script = [
    "cd /data/local/tmp/check_audio",
    'cur() { v=$(tinymix2 -D 0 get "$1"); case "$v" in On) echo 1 ;;'
    ' Off) echo 0 ;; *"> "*) v=${v#*> }; echo "${v%%,*}" ;;'
    ' *) echo "${v%% *}" ;; esac; }',
]
script += [f"s{i}=$(cur '{name}')" for i, name in enumerate(controls)]
for device in ("Speaker", "Earpiece", "Mic"):
    script += apply(device, "Disable")
script += apply("verb") + apply("Mic") + ["sleep 1", record("silence")]
for device in ("Speaker", "Earpiece"):
    script += apply(device)
    script += [f"tinyplay2 tone.wav -D 0 -d {pcm[device]} >/dev/null &",
               "sleep 0.5", record(device), "wait"]
    script += apply(device, "Disable")
# A call moves the output while sound is playing, as the speaker button does.
# Each tinymix2 takes longer than ALSA waits for a stalled stream, so the new
# output goes on before the old one goes off, and the input both use stays
def leave(device):
    return [c for c in apply(device, "Disable") if "RX_MACRO RX0 MUX" not in c]

script += apply("Speaker")
script += [f"tinyplay2 long.wav -D 0 -d {pcm['Speaker']} >/dev/null 2>&1 & p=$!",
           record("moved_from")]
script += apply("Earpiece") + leave("Speaker") + [record("moved_to")]
script += apply("Speaker") + leave("Earpiece") + [record("moved_back")]
script += ["kill $p 2>/dev/null; wait $p 2>/dev/null"] + apply("Speaker", "Disable")
script += apply("Mic", "Disable")
script += [f"tinymix2 -D 0 set '{name}' \"$s{i}\" >/dev/null"
           for i, name in enumerate(controls)]
open(f"{work}/run.sh", "w").write("\n".join(script) + "\n")

for name, seconds in (("tone", 3), ("long", 10)):
    with wave.open(f"{work}/{name}.wav", "wb") as w:
        w.setparams((1, 2, 48000, 0, "NONE", ""))
        w.writeframes(b"".join(
            struct.pack("<h", int(8192 * math.sin(2 * math.pi * i / 48)))
            for i in range(seconds * 48000)))
EOF
on_phone 'mkdir -p /data/local/tmp/check_audio'
adb push "$work/tone.wav" "$work/long.wav" "$work/run.sh" /data/local/tmp/check_audio/ >/dev/null
on_phone 'sh /data/local/tmp/check_audio/run.sh'
for name in silence Speaker Earpiece moved_from moved_to moved_back; do
    adb pull "/data/local/tmp/check_audio/$name.wav" "$work/" >/dev/null 2>&1
done
python3 -I - "$work" <<'EOF' || failed=1
import math, struct, sys, wave

failed = 0

def check(ok, text):
    global failed
    failed |= not ok
    print("PASS" if ok else "FAIL", text)

def load(name):
    try:
        with wave.open(f"{sys.argv[1]}/{name}.wav") as w:
            data = w.readframes(w.getnframes())
    except (OSError, EOFError, wave.Error):
        return ()
    # The middle half second, clear of the clicks at both ends
    return struct.unpack(f"<{len(data) // 2}h", data)[12000:36000]

def tone(samples):
    """Amplitude of the 1 kHz part."""
    if not samples:
        return 0.0
    re = sum(s * math.cos(2 * math.pi * i / 48) for i, s in enumerate(samples))
    im = sum(s * math.sin(2 * math.pi * i / 48) for i, s in enumerate(samples))
    return 2 * math.hypot(re, im) / len(samples)

silence = load("silence")
rms = math.sqrt(sum(s * s for s in silence) / len(silence)) if silence else 0
check(rms > 0, f"the built-in mic records (noise level {rms:.0f})")
def heard(name, text):
    level = tone(load(name))
    gain = 20 * math.log10(max(level, 0.01) / max(tone(silence), 0.01))
    check(gain >= 20 and level >= 10, f"{text} (tone {level:.0f}, {gain:+.0f} dB)")
    return level

speaker = heard("Speaker", "the mic hears the speaker")
heard("Earpiece", "the mic hears the earpiece")
heard("moved_from", "a long tone starts on the speaker")
heard("moved_to", "it moves to the earpiece while playing")
back = tone(load("moved_back"))
check(back >= speaker / 2, f"and back to the speaker while playing (tone {back:.0f})")
sys.exit(failed)
EOF

exit $failed
