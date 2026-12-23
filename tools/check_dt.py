#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

"""Check the built device tree and its overlay against known board facts.

Usage: check_dt.py <board.dtb> <empty.dtbo>

A wrong value here usually means a phone that resets without any output, so
it is cheaper to catch it on the host.
"""

import os
import struct
import subprocess
import sys
import tempfile

# Start: size of every fixed region. Read from the stock boot image and a
# running phone. OPPO moved many of them away from the Qualcomm defaults.
REGIONS = {
    0x45700000: 0x600000,  # hypervisor
    0x45e00000: 0x140000,  # xbl, aop
    0x45fff000: 0x1000,  # sec_apps
    0x46000000: 0x200000,  # smem
    0x46200000: 0x3800000,  # removed
    0x5c000000: 0xf00000,  # splash
    0x5cf00000: 0x100000,  # dfps
    0x5e400000: 0x1400000,  # qseecom
    0x5f800000: 0x1e00000,  # cdsp_sec
    0x61600000: 0x200000,  # ramoops
    0x6ab00000: 0x500000,  # camera
    0x6b000000: 0x8e00000,  # modem
    0x73e00000: 0x500000,  # venus
    0x74300000: 0x200000,  # wlan_msa
    0x74500000: 0x1e00000,  # cdsp
    0x76300000: 0x2000000,  # adsp_pil
    0x78300000: 0x10000,  # ipa_fw
    0x78310000: 0x5000,  # ipa_gsi
    0x78315000: 0x2000,  # gpu
}
# The bootloader of this phone skips every device tree and overlay that does not
# list the project number of the phone. realme 5, 5s: 19631. 5 NFC: 19632.
# 5i: 19743.
PROJECTS = [19631, 19632, 19743]

# End of RAM on the 3 GB phones. RAM starts at 0x40000000.
RAM_END_3GB = 0x100000000

RAMOOPS = {
    'record-size': 0x40000,
    'console-size': 0x80000,
    'pmsg-size': 0x80000,
    'ecc-size': 16,
}

# Highest voltage the board may ask for, in microvolts.
MAX_VOLTAGE = {
    'l11': 1952000,  # eMMC I/O
    'l24': 2950000,  # eMMC
    'l5': 2950000,  # microSD I/O
    'l22': 2950000,  # microSD
}

GPIO_ACTIVE_HIGH = 0
GPIO_ACTIVE_LOW = 1

KEY_VOLUMEDOWN = 114
KEY_VOLUMEUP = 115


class Node:
    def __init__(self, name):
        self.name = name
        self.props = {}
        self.children = {}

    def cells(self, prop):
        data = self.props[prop]
        return list(struct.unpack(f'>{len(data) // 4}I', data))

    def strings(self, prop):
        return self.props[prop].decode().rstrip('\0').split('\0')

    def walk(self):
        yield self
        for child in self.children.values():
            yield from child.walk()

    def as_dict(self):
        return self.props, {n: c.as_dict() for n, c in self.children.items()}


def parse(path):
    with open(path, 'rb') as f:
        blob = f.read()
    magic, _, off_struct, off_strings = struct.unpack_from('>4I', blob)
    if magic != 0xd00dfeed:
        sys.exit(f'{path}: not a device tree blob')

    pos = off_struct
    stack = [Node('')]
    while True:
        (token,) = struct.unpack_from('>I', blob, pos)
        pos += 4
        if token == 1:  # FDT_BEGIN_NODE
            end = blob.index(b'\0', pos)
            node = Node(blob[pos:end].decode())
            pos = (end + 4) & ~3
            stack[-1].children[node.name] = node
            stack.append(node)
        elif token == 2:  # FDT_END_NODE
            stack.pop()
        elif token == 3:  # FDT_PROP
            size, name_off = struct.unpack_from('>2I', blob, pos)
            pos += 8
            start = off_strings + name_off
            name = blob[start:blob.index(b'\0', start)].decode()
            stack[-1].props[name] = blob[pos:pos + size]
            pos = (pos + size + 3) & ~3
        elif token == 9:  # FDT_END
            return stack[0].children['']


class Checker:
    def __init__(self):
        self.failed = 0
        self.passed = 0

    def equal(self, what, actual, expected):
        if actual == expected:
            self.passed += 1
            return
        self.failed += 1

        def show(value):
            return hex(value) if isinstance(value, int) else repr(value)

        print(f'FAIL: {what}: got {show(actual)}, expected {show(expected)}')


def check_memory(check, root):
    reserved = {}
    nodes = {}
    for node in root.children['reserved-memory'].children.values():
        if 'reg' not in node.props:
            continue
        cells = node.cells('reg')
        start = cells[0] << 32 | cells[1]
        reserved[start] = cells[2] << 32 | cells[3]
        nodes[start] = node

    for start in sorted(REGIONS.keys() | reserved.keys()):
        check.equal(f'size of region {start:#x}', reserved.get(start), REGIONS.get(start))
        if start in nodes:
            check.equal(f'region {start:#x} is no-map', 'no-map' in nodes[start].props, True)

    ordered = sorted(reserved.items())
    for (start, size), (following, _) in zip(ordered, ordered[1:]):
        check.equal(f'region {start:#x} overlaps {following:#x}', start + size > following, False)
    for start, size in ordered:
        check.equal(f'region {start:#x} fits a 3 GB phone', start + size <= RAM_END_3GB, True)

    ramoops = nodes.get(0x61600000)
    check.equal('ramoops node exists', ramoops is not None, True)
    if ramoops:
        check.equal('ramoops compatible', ramoops.strings('compatible'), ['ramoops'])
        for prop, value in RAMOOPS.items():
            actual = ramoops.cells(prop)[0] if prop in ramoops.props else None
            check.equal(f'ramoops {prop}', actual, value)


def check_board(check, root, soc, by_phandle):
    def supply(node, prop):
        return by_phandle[node.cells(prop)[0]].name if prop in node.props else None

    check.equal('compatible', root.strings('compatible'), ['realme,trinket', 'qcom,sm6125'])
    check.equal('msm-id', root.cells('qcom,msm-id'), [394, 0x10000])
    check.equal('board-id', root.cells('qcom,board-id'), [0x22, 0])
    projects = root.cells('oppo,dtsi_no') if 'oppo,dtsi_no' in root.props else None
    check.equal('OPPO projects', projects, PROJECTS)
    check.equal('has symbols', '__symbols__' in root.children, True)

    aliases = root.children.get('aliases', Node('')).props
    check.equal('mmc0 alias', aliases.get('mmc0'), b'/soc@0/mmc@4744000\0')
    check.equal('mmc1 alias', aliases.get('mmc1'), b'/soc@0/mmc@4784000\0')

    enabled = {
        'mmc@4744000': True,
        'mmc@4784000': True,
        'usb@4ef8800': True,
        'phy@1613000': True,
        'watchdog@f017000': True,
        'ufshc@4804000': False,
        'phy@4807000': False,
    }
    for name, expected in enabled.items():
        node = soc.children.get(name)
        actual = node is not None and node.props.get('status', b'okay\0') == b'okay\0'
        check.equal(f'{name} enabled', actual, expected)

    emmc = soc.children['mmc@4744000']
    check.equal('eMMC vmmc', supply(emmc, 'vmmc-supply'), 'l24')
    check.equal('eMMC vqmmc', supply(emmc, 'vqmmc-supply'), 'l11')
    sdcard = soc.children['mmc@4784000']
    check.equal('microSD vmmc', supply(sdcard, 'vmmc-supply'), 'l22')
    check.equal('microSD vqmmc', supply(sdcard, 'vqmmc-supply'), 'l5')
    # phandle, pin, flags
    check.equal('microSD card detect', sdcard.cells('cd-gpios')[1:], [98, GPIO_ACTIVE_HIGH])

    usb_phy = soc.children['phy@1613000']
    check.equal('USB vdd', supply(usb_phy, 'vdd-supply'), 'l7')
    check.equal('USB pll', supply(usb_phy, 'vdda-pll-supply'), 'l10')
    check.equal('USB dpdm', supply(usb_phy, 'vdda-phy-dpdm-supply'), 'l15')
    check.equal('USB peripheral mode',
                soc.children['usb@4ef8800'].children['usb@4e00000'].strings('dr_mode'),
                ['peripheral'])

    # 6.18 reads every GPIO at start. One owned by the secure world resets
    # the phone.
    check.equal('protected GPIOs',
                soc.children['pinctrl@500000'].cells('gpio-reserved-ranges'),
                [0, 4, 22, 2, 28, 6])


def check_voltages(check, root):
    # Too much voltage can damage the storage for good.
    regulators = [n for n in root.walk() if n.name == 'regulators-0']
    check.equal('regulator groups', len(regulators), 1)
    for name, limit in MAX_VOLTAGE.items():
        for group in regulators:
            actual = group.children[name].cells('regulator-max-microvolt')[0]
            check.equal(f'{name} maximum {actual} is safe', actual <= limit, True)


def check_keys(check, root):
    for name in ('pwrkey', 'resin'):
        status = [n.props.get('status', b'okay\0') for n in root.walk() if n.name == name]
        check.equal(f'{name} enabled', status, [b'okay\0'])

    # The opposite of the Xiaomi boards.
    resin = [n for n in root.walk() if n.name == 'resin']
    check.equal('resin key', [n.cells('linux,code') for n in resin], [[KEY_VOLUMEUP]])
    keys = root.children['gpio-keys'].children.values()
    # phandle, pin, flags
    check.equal('gpio keys', [(n.cells('gpios')[1:], n.cells('linux,code')) for n in keys],
                [([5, GPIO_ACTIVE_LOW], [KEY_VOLUMEDOWN])])


def check_screen(check, root):
    screens = [n for n in root.children['chosen'].children.values()
               if n.strings('compatible') == ['simple-framebuffer']]
    check.equal('framebuffer count', len(screens), 1)
    for node in screens:
        check.equal('framebuffer reg', node.cells('reg'), [0, 0x5c000000, 0, 720 * 1600 * 4])
        geometry = [node.cells(p)[0] for p in ('width', 'height', 'stride')]
        check.equal('framebuffer geometry', geometry, [720, 1600, 720 * 4])
        check.equal('framebuffer format', node.strings('format'), ['a8r8g8b8'])


def check_display(check, root, soc, by_phandle):
    mdss = soc.children['display-subsystem@5e00000']
    dsi = mdss.children['dsi@5e94000']
    panel = dsi.children['panel@0']
    for name, node in (('mdss', mdss), ('dsi', dsi), ('dsi phy', mdss.children['phy@5e94400'])):
        check.equal(f'{name} status', node.strings('status'), ['okay'])
    # The panel driver looks for this one to leave an unknown panel alone
    check.equal('panel compatible', panel.strings('compatible'), ['realme,trinket-panel'])
    check.equal('panel reset gpio', panel.cells('reset-gpios')[1:], [90, 1])
    out = dsi.children['ports'].children['port@1'].children['endpoint']
    check.equal('dsi data lanes', out.cells('data-lanes'), [0, 1, 2])
    # Asserting the display block's reset often resets the phone
    check.equal('no display reset', 'resets' in mdss.props, False)


def check_audio_dsp(check, soc, by_phandle):
    adsp = soc.children.get('remoteproc@ab00000')
    enabled = adsp is not None and adsp.strings('status') == ['okay']
    check.equal('audio DSP enabled', enabled, True)
    if not enabled:
        return
    # The stock firmware is built to run at this address
    region = by_phandle[adsp.cells('memory-region')[0]]
    check.equal('audio DSP memory', region.cells('reg'), [0, 0x76300000, 0, 0x2000000])
    # Through a link to the modem partition. The protection domain files that
    # pd-mapper reads are next to the firmware there.
    check.equal('audio DSP firmware', adsp.strings('firmware-name'),
                ['qcom/sm6125/realme/trinket/image/adsp_v2.mdt'])
    apr = adsp.children['glink-edge'].children['apr']
    check.equal('audio services', sorted(n for n in apr.children if n.startswith('service@')),
                ['service@3', 'service@4', 'service@7', 'service@8',
                 # calls: MVM, CVS and CVP
                 'service@9', 'service@a', 'service@b'])
    # The stream ID the stock system uses for audio
    dais = apr.children['service@7'].children['dais']
    check.equal('audio stream ID', dais.cells('iommus')[1:], [0x41, 0])


def check_modem(check, root, soc, by_phandle):
    mss = soc.children.get('remoteproc@6080000')
    enabled = mss is not None and mss.strings('status') == ['okay']
    check.equal('modem enabled', enabled, True)
    if not enabled:
        return
    region = by_phandle[mss.cells('memory-region')[0]]
    check.equal('modem memory', region.cells('reg'), [0, 0x6b000000, 0, 0x8e00000])
    check.equal('modem firmware', mss.strings('firmware-name'),
                ['qcom/sm6125/realme/trinket/image/modem.mdt'])

    # Where the modem's file server hands data to the modem
    shared = root.children['reserved-memory'].children.get('rmtfs')
    check.equal('modem shared memory', shared is not None, True)
    if shared is None:
        return
    # 2 MiB, as in the stock system, and a guard page on each side
    check.equal('modem shared memory size', shared.cells('size'), [0, 0x202000])
    check.equal('modem shared memory guard pages', 'qcom,use-guard-pages' in shared.props, True)
    # The modem cannot reach above 4 GiB
    base_hi, base_lo, size_hi, size_lo = shared.cells('alloc-ranges')
    check.equal('modem shared memory below 4 GiB',
                base_hi == 0 and size_hi == 0 and base_lo + size_lo <= RAM_END_3GB, True)
    # The modem and the location engine, as in the stock system
    check.equal('modem shared memory owners', shared.cells('qcom,vmid'), [0xf, 0x2b])
    check.equal('modem shared memory client', shared.cells('qcom,client-id'), [1])


def check_sound(check, root, soc):
    card = root.children.get('sound')
    check.equal('sound card', card is not None, True)
    if card is None:
        return
    check.equal('sound card compatible', card.strings('compatible'), ['qcom,sm6125-sndcard'])
    # The UCM profile is found by the driver and this name
    check.equal('sound card name', card.strings('model'), ['realme-trinket'])
    # The codec macros and their SoundWire masters
    for name in ('codec@a440000', 'soundwire@a450000', 'codec@a460000',
                 'soundwire@a470000', 'codec@a4a0000'):
        node = soc.children.get(name)
        enabled = node is not None and node.props.get('status', b'okay\0') == b'okay\0'
        check.equal(f'{name} enabled', enabled, True)
    # The DSP firmware refuses votes for the LPASS core and codec blocks, and a
    # macro that asks for one never probes
    for name in ('codec@a440000', 'codec@a460000', 'codec@a4a0000'):
        clocks = set(soc.children[name].strings('clock-names'))
        check.equal(f'{name} power votes', sorted(clocks & {'macro', 'dcodec'}), [])
    codec = root.children['audio-codec']
    check.equal('codec reset pin', codec.cells('reset-gpios')[1:], [120, 1])
    amp = root.children['audio-amplifier']
    check.equal('speaker amplifier pin', amp.cells('mode-gpios')[1:], [94, 0])
    # Three pulses select the mode the stock system uses
    check.equal('speaker amplifier mode', amp.cells('awinic,mode'), [3])
    # Calls go from the modem to the codec inside the DSP. The audio HAL takes
    # the PCM with "voice" in its name, and the DSP has three services for it
    check.equal('voice link', any(n.strings('link-name') == ['CS-Voice']
                                  for n in card.children.values()), True)
    services = {c for n in soc.walk() if 'compatible' in n.props
                for c in n.strings('compatible')}
    for name in ('qcom,q6mvm', 'qcom,q6cvs', 'qcom,q6cvp', 'qcom,q6voice-dais'):
        check.equal(f'{name} present', name in services, True)


def check_overlay(check, dtb, dtbo, root):
    overlay = parse(dtbo)
    check.equal('overlay properties', overlay.props, {
        'qcom,msm-id': struct.pack('>2I', 394, 0x10000),
        'qcom,board-id': struct.pack('>2I', 0x22, 0),
        'oppo,dtsi_no': struct.pack('>3I', *PROJECTS),
    })
    # The bootloader of this phone refuses an overlay that uses no label of the
    # main device tree. Newer versions of libufdt accept it, and so does dtc.
    fixups = overlay.children.get('__fixups__')
    labels = list(fixups.props) if fixups else []
    symbols = root.children['__symbols__'].props
    check.equal('overlay uses a label', len(labels) > 0, True)
    check.equal('overlay labels missing in the main tree',
                [name for name in labels if name not in symbols], [])
    with tempfile.TemporaryDirectory() as tmp:
        merged = os.path.join(tmp, 'merged.dtb')
        subprocess.run(['fdtoverlay', '-i', dtb, '-o', merged, dtbo], check=True)
        check.equal('overlay changes nothing', parse(merged).as_dict() == root.as_dict(), True)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    dtb, dtbo = sys.argv[1:]

    root = parse(dtb)
    by_phandle = {n.cells('phandle')[0]: n for n in root.walk() if 'phandle' in n.props}

    check = Checker()
    check_memory(check, root)
    check_board(check, root, root.children['soc@0'], by_phandle)
    check_voltages(check, root)
    check_keys(check, root)
    check_screen(check, root)
    check_display(check, root, root.children['soc@0'], by_phandle)
    check_audio_dsp(check, root.children['soc@0'], by_phandle)
    check_modem(check, root, root.children['soc@0'], by_phandle)
    check_sound(check, root, root.children['soc@0'])
    check_overlay(check, dtb, dtbo, root)

    if check.failed:
        sys.exit(f'{check.failed} of {check.failed + check.passed} checks failed')
    print(f'OK: {check.passed} checks passed')


if __name__ == '__main__':
    main()
