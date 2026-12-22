#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Prepares a throwaway aarch64 Linux machine (the runner of
# .github/workflows/arm64.yml) for the host tests. Changes system settings with
# sudo: not for a machine you keep.
#
#   tools/host/ci-arm64-setup.sh <archive.tar.gz> <folder>
#
# Unpacks the archive into the folder, installs what the build needs, and
# writes the machine's CPU, kernel and page size to machine.txt.
set -euo pipefail

archive=$1
folder=$2

mkdir -p "$folder"
tar xzf "$archive" -C "$folder"

packages=()
command -v ninja >/dev/null || packages+=(ninja-build)
[[ -f /usr/include/zlib.h ]] || packages+=(zlib1g-dev)
if [[ ${#packages[@]} -gt 0 ]]; then
    sudo apt-get update -q
    sudo apt-get install -y -q "${packages[@]}"
fi

# The difftest's reference CPU dies on some words; a dump of it takes seconds.
sudo sysctl -q -w kernel.core_pattern=core
# 32-bit bionic keeps a mutex owner's thread id in 16 bits
# (tools/host/README.md, "Thread ids above 65535").
if (($(cat /proc/sys/kernel/pid_max) > 65535)); then
    sudo sysctl -q -w kernel.pid_max=65535
fi

# The guest's ICU reads its data from the phone's own path.
icu_data=$(cd "$folder" && pwd)/runtime/icu4c_source-prefix/src/icu4c_source/source/data/in
if [[ -d $icu_data ]]; then
    sudo mkdir -p /apex/com.android.i18n/etc
    sudo ln -sfn "$icu_data" /apex/com.android.i18n/etc/icu
fi

{
    lscpu
    echo
    uname -a
    echo "page size: $(getconf PAGE_SIZE)"
    echo "pid_max: $(cat /proc/sys/kernel/pid_max)"
    echo "MIDR_EL1: $(cat /sys/devices/system/cpu/cpu0/regs/identification/midr_el1 2>/dev/null || echo unreadable)"
    free -m
} | tee machine.txt
