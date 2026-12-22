#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

"""Check a boot or recovery image before it goes near a phone.

Usage: check_bootimg.py [--recovery] <image>
"""

import argparse
import re
import struct
import sys
import zlib

PAGE_SIZE = 4096
PARTITION_SIZE = 67108864
# The bootloader passes on the first command line field of the header only, and
# drops extra_cmdline, where mkbootimg puts the rest.
CMDLINE_FIELD = 511
# Appended by the bootloader. 750 measured on the reference phone.
BOOTLOADER_CMDLINE = 800
# COMMAND_LINE_SIZE of arm64. The kernel cuts the rest without a message.
CMDLINE_LIMIT = 2048

# The bootloader puts kernel, device tree and ramdisk between the kernel load
# address (0x40080000) and the hypervisor (0x45700000), and keeps 2 MiB for the
# device tree. Its real window may be smaller. This is the hard limit.
MEMORY_WINDOW = 0x45700000 - 0x40080000 - 0x200000

FDT_MAGIC = b'\xd0\x0d\xfe\xed'
DT_TABLE_MAGIC = b'\xd7\xb7\xab\x1e'


def fail(message):
    sys.exit(f'FAIL: {message}')


def page_align(size):
    return (size + PAGE_SIZE - 1) // PAGE_SIZE * PAGE_SIZE


def c_string(data):
    return data.split(b'\0', 1)[0].decode()


def builtin_cmdline(kernel):
    start = kernel.find(b'IKCFG_ST')
    if start < 0:
        fail('kernel has no embedded config (CONFIG_IKCONFIG)')
    config = zlib.decompressobj(31).decompress(kernel[start + 8:]).decode()
    match = re.search(r'^CONFIG_CMDLINE="(.*)"$', config, re.M)
    return match.group(1) if match else ''


def check(image, recovery):
    if image[:8] != b'ANDROID!':
        fail('not a boot image')
    if len(image) > PARTITION_SIZE:
        fail(f'{len(image)} bytes does not fit the partition ({PARTITION_SIZE})')

    kernel_size, _, ramdisk_size, _, second_size = struct.unpack_from('<5I', image, 8)
    page_size, version = struct.unpack_from('<2I', image, 36)
    if version != 1:
        fail(f'header version {version}, expected 1')
    if page_size != PAGE_SIZE:
        fail(f'page size {page_size}, expected {PAGE_SIZE}')
    if ramdisk_size == 0:
        # The bootloader then passes skip_initramfs and a root= of its own.
        fail('the ramdisk is empty')

    payload = image[PAGE_SIZE:PAGE_SIZE + kernel_size]
    if payload[:2] != b'\x1f\x8b':
        fail('the kernel is not gzip compressed')
    decompressor = zlib.decompressobj(31)
    kernel = decompressor.decompress(payload)
    dtb = decompressor.unused_data
    if kernel[56:60] != b'ARM\x64':
        fail('the kernel is not an arm64 Image')
    version_string = re.search(rb'Linux version [^\n\0]+', kernel)
    if not version_string:
        fail('the kernel has no version string')
    # Includes .bss, which is not in the file.
    image_size = struct.unpack_from('<Q', kernel, 16)[0]
    if image_size + ramdisk_size > MEMORY_WINDOW:
        fail(f'kernel ({image_size}) and ramdisk ({ramdisk_size}) need more than '
             f'{MEMORY_WINDOW} bytes of memory')
    if dtb[:4] != FDT_MAGIC:
        fail('no device tree is appended to the kernel')
    if struct.unpack_from('>I', dtb, 4)[0] != len(dtb):
        fail('expected exactly one appended device tree')

    if recovery:
        size, offset = struct.unpack_from('<IQ', image, 1632)
        expected = (PAGE_SIZE + page_align(kernel_size) + page_align(ramdisk_size)
                    + page_align(second_size))
        if size == 0:
            fail('no recovery overlay image')
        if offset != expected:
            fail(f'recovery overlay offset {offset}, expected {expected}')
        if image[offset:offset + 4] != DT_TABLE_MAGIC:
            fail('the recovery overlay is not an overlay image')

    cmdline = c_string(image[64:576]) + c_string(image[608:1632])
    if len(cmdline) > CMDLINE_FIELD:
        fail(f'command line of {len(cmdline)} characters, the bootloader drops '
             f'everything past {CMDLINE_FIELD}: {cmdline[CMDLINE_FIELD:]!r}')
    builtin = builtin_cmdline(kernel)
    total = len(cmdline) + len(builtin) + BOOTLOADER_CMDLINE
    if total >= CMDLINE_LIMIT:
        fail(f'command line of about {total} characters, limit {CMDLINE_LIMIT}')

    print(version_string.group().decode())
    print(f'OK: {len(image)} bytes, command line {len(cmdline)} of {CMDLINE_FIELD} characters, '
          f'about {total} of {CMDLINE_LIMIT} with the bootloader\'s')


def main():
    parser = argparse.ArgumentParser(description='Check a boot or recovery image.')
    parser.add_argument('--recovery', action='store_true', help='require a recovery overlay')
    parser.add_argument('image')
    args = parser.parse_args()
    with open(args.image, 'rb') as f:
        check(f.read(), args.recovery)


if __name__ == '__main__':
    main()
