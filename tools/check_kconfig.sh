#!/bin/sh
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Usage: check_kconfig.sh <kernel source> <out dir>
#
# Configures the kernel in <out dir> and fails when
# - Kconfig drops or changes an option that the device fragment asks for.
#   Kconfig does this silently when a dependency is missing.
# - the result lacks an option of the common fragment for mainline devices
#   (kernel/mainline/configs/fragments/common.config) that is not listed
#   below as left out on purpose. Android userspace needs those.

set -eu

[ $# -eq 2 ] || { echo "usage: $0 <kernel source> <out dir>" >&2; exit 2; }

src=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
fragment="$src/arch/arm64/configs/realme_trinket.config"
top=$(cd "$(dirname "$0")/../../../.." && pwd)
common="$top/kernel/mainline/configs/fragments/common.config"

# Left out of the common fragment on purpose:
#   ANDROID_BINDER_IPC_RUST  a module, and init needs binder before modules
#   ASHMEM_RUST              no ashmem driver, Android uses memfd here
#   MEMCG_V1                 Android uses the cgroup v2 memory controller
#   MEMFD_ASHMEM_SHIM        ashmem ioctls on a memfd, off in gki_defconfig too
#   MODULE_SIG_ALL           gki_defconfig signs its modules
#   RD_XZ                    the ramdisks are gzip
skip="ANDROID_BINDER_IPC_RUST ASHMEM_RUST MEMCG_V1 MEMFD_ASHMEM_SHIM
MODULE_SIG_ALL RD_XZ"

[ -f "$fragment" ] || { echo "missing fragment: $fragment" >&2; exit 1; }
[ -f "$common" ] || { echo "missing fragment: $common" >&2; exit 1; }

kmake() {
    make -s -C "$src" O="$out" ARCH=arm64 LLVM="${LLVM:-1}" "$@"
}

kmake gki_defconfig
(cd "$out" && "$src/scripts/kconfig/merge_config.sh" -m -O "$out" "$out/.config" "$fragment") > "$out/merge.log"
kmake olddefconfig

# compare <fragment> <message> [symbols to skip]
# Sets $count to the number of options compared and $lost on a difference.
compare() {
    count=0
    while IFS= read -r line; do
        case "$line" in
            CONFIG_*=n) symbol=${line%=n} want=unset ;;
            CONFIG_*=*) symbol=${line%%=*} want=value ;;
            "# CONFIG_"*" is not set")
                symbol=${line#"# "}
                symbol=${symbol%" is not set"}
                want=unset
                ;;
            *) continue ;;
        esac
        case " $(echo ${3:-}) " in *" ${symbol#CONFIG_} "*) continue ;; esac
        count=$((count + 1))
        if [ $want = value ]; then
            grep -qxF "$line" "$out/.config" && continue
        else
            # An invisible symbol has no line at all, which is also "not set".
            grep -q "^$symbol=" "$out/.config" || continue
        fi
        echo "$2: $line"
        lost=1
    done < "$1"
    [ "$count" -gt 0 ] || { echo "no options in $1" >&2; exit 1; }
}

lost=0
compare "$fragment" LOST
kept=$count
compare "$common" "MISSING from common.config" "$skip"

[ "$lost" -eq 0 ] || exit 1
echo "OK: $kept options kept, $count from common.config present"
