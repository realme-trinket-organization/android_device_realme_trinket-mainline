#!/bin/sh
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Usage: make_test_recovery.sh <kernel source> <out dir> <old recovery image>
#
# Builds our kernel and puts it under the ramdisk of a recovery that is known
# to work, as <out dir>/test-recovery.img. This tests the kernel on its own,
# before any Android build of ours exists.
#
# Environment:
#   LLVM           Passed to the kernel build. Default: 1, the host's clang
#   KERNEL_IMAGE   Use this Image.gz and skip the kernel build
#   MKBOOTIMG_DIR  Default: system/tools/mkbootimg in the source tree
#   MKDTBOIMG      Default: mkdtboimg.py of system/libufdt in the source tree

set -eu

[ $# -eq 3 ] || { echo "usage: $0 <kernel source> <out dir> <old recovery image>" >&2; exit 2; }

tools=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$tools/../../../.." && pwd)
mkbootimg_dir=${MKBOOTIMG_DIR:-$top/system/tools/mkbootimg}
mkdtboimg=${MKDTBOIMG:-$top/system/libufdt/utils/src/mkdtboimg.py}

src=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
old=$(realpath "$3")
image=$out/test-recovery.img

# After a failure there must be no image left that looks ready to flash.
rm -f "$image"

for f in "$mkbootimg_dir/mkbootimg.py" "$mkbootimg_dir/unpack_bootimg.py" "$mkdtboimg" "$old"; do
    [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }
done
case "$out/" in
    "$top/out/"*) echo "use an out dir outside the Android out dir" >&2; exit 1 ;;
esac

dtb=qcom/sm6125-realme-trinket.dtb
dtbo=qcom/sm6125-realme-trinket-empty.dtbo

"$tools/check_kconfig.sh" "$src" "$out"

# The device trees go first: they take seconds, and a bad one makes the
# kernel build pointless.
kmake() {
    make -s -C "$src" O="$out" ARCH=arm64 LLVM="${LLVM:-1}" -j"$(nproc)" "$@"
}
kmake "$dtb" "$dtbo"
"$tools/check_dt.py" "$out/arch/arm64/boot/dts/$dtb" "$out/arch/arm64/boot/dts/$dtbo"

if [ -n "${KERNEL_IMAGE:-}" ]; then
    kernel=$KERNEL_IMAGE
else
    kmake Image.gz
    kernel=$out/arch/arm64/boot/Image.gz
fi

work=$out/test-recovery
rm -rf "$work"
mkdir -p "$work/overlay"

cat "$kernel" "$out/arch/arm64/boot/dts/$dtb" > "$work/kernel"
"$mkdtboimg" create "$work/dtbo.img" --page_size=4096 "$out/arch/arm64/boot/dts/$dtbo"

args=$("$mkbootimg_dir/unpack_bootimg.py" --boot_img "$old" --out "$work/old" --format=mkbootimg)
# Keep the version of the old recovery. The keymaster is bound to it.
os_version=$(echo "$args" | sed -n 's/.*--os_version \([^ ]*\).*/\1/p')
os_patch_level=$(echo "$args" | sed -n 's/.*--os_patch_level \([^ ]*\).*/\1/p')

# adb needs the USB controller name of this kernel. A second archive after the
# first one replaces the file.
if [ "$(head -c 2 "$work/old/ramdisk" | od -An -tx1 | tr -d ' ')" != 1f8b ]; then
    echo "the old ramdisk is not gzip compressed" >&2
    exit 1
fi
gzip -dc "$work/old/ramdisk" | cpio -i --quiet --to-stdout prop.default > "$work/prop.default"
[ -s "$work/prop.default" ] || { echo "no prop.default in the old ramdisk" >&2; exit 1; }
{
    grep -v '^sys\.usb\.controller=' "$work/prop.default"
    echo "sys.usb.controller=4e00000.usb"
} > "$work/overlay/prop.default"
chmod 644 "$work/overlay/prop.default"
(cd "$work/overlay" && echo prop.default | cpio -o -H newc -R 0:0 --quiet | gzip -n) > "$work/overlay.gz"
cat "$work/old/ramdisk" "$work/overlay.gz" > "$work/ramdisk"

cmdline="console=tty0 ignore_loglevel printk.devkmsg=on panic=30 softlockup_panic=1 hardlockup_panic=1"
cmdline="$cmdline clk_ignore_unused pd_ignore_unused regulator_ignore_unused"
cmdline="$cmdline androidboot.hardware=qcom androidboot.selinux=permissive"
cmdline="$cmdline androidboot.usbcontroller=4e00000.usb androidboot.configfs=true"
cmdline="$cmdline androidboot.boot_devices=soc@0/4744000.mmc"

"$mkbootimg_dir/mkbootimg.py" \
    --header_version 1 \
    --pagesize 4096 \
    --base 0 \
    --kernel_offset 0x8000 \
    --ramdisk_offset 0x1000000 \
    --tags_offset 0x100 \
    --os_version "$os_version" \
    --os_patch_level "$os_patch_level" \
    --cmdline "$cmdline" \
    --kernel "$work/kernel" \
    --ramdisk "$work/ramdisk" \
    --recovery_dtbo "$work/dtbo.img" \
    --output "$work/test-recovery.img"

"$tools/check_bootimg.py" --recovery "$work/test-recovery.img"
mv "$work/test-recovery.img" "$image"
echo "$image"
