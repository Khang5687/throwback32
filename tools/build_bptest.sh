#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Builds the Tango row H9 probe (tests/hard/bptest.cc) with Google Breakpad's
# client sources, which this repository does not carry:
#   tools/build_bptest.sh <breakpad checkout> <output directory>
# The checkout needs third_party/lss (linux-syscall-support) inside src/.
# Writes three files to the output directory:
#   libtb32_bptest.so  the guest library throwback32-run calls `main` in
#   tb32-bptest.apk    that library packaged by tools/make_test_apk.py
#   tb32-arm32-bptest  an ARMv7 executable for the platform's own translator
# Tested with breakpad 94c818ea and lss 29164a8, NDK 29.
set -eu
if [ $# -ne 2 ]; then
    echo "usage: $0 <breakpad checkout> <output directory>" >&2
    exit 2
fi
BREAKPAD=$(cd "$1" && pwd)
OUT=$2
ROOT=$(cd "$(dirname "$0")/.." && pwd)
NDK=${ANDROID_NDK_ROOT:?set ANDROID_NDK_ROOT}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
CXX=$BIN/clang++
STRIP=$BIN/llvm-strip
S=$BREAKPAD/src
test -f "$S/third_party/lss/linux_syscall_support.h" || {
    echo "missing $S/third_party/lss/linux_syscall_support.h" >&2
    exit 2
}
mkdir -p "$OUT"

SRCS="$S/client/linux/crash_generation/crash_generation_client.cc
$S/client/linux/dump_writer_common/thread_info.cc
$S/client/linux/dump_writer_common/ucontext_reader.cc
$S/client/linux/handler/exception_handler.cc
$S/client/linux/handler/minidump_descriptor.cc
$S/client/linux/log/log.cc
$S/client/linux/microdump_writer/microdump_writer.cc
$S/client/linux/minidump_writer/linux_dumper.cc
$S/client/linux/minidump_writer/linux_ptrace_dumper.cc
$S/client/linux/minidump_writer/minidump_writer.cc
$S/client/linux/minidump_writer/pe_file.cc
$S/client/minidump_file_writer.cc
$S/common/convert_UTF.cc
$S/common/md5.cc
$S/common/string_conversion.cc
$S/common/linux/breakpad_getcontext.S
$S/common/linux/elfutils.cc
$S/common/linux/file_id.cc
$S/common/linux/guid_creator.cc
$S/common/linux/linux_libc_support.cc
$S/common/linux/memory_mapped_file.cc
$S/common/linux/safe_readlink.cc"

# The guest flags of runtime/CMakeLists.txt (ARMBAT_GUEST_ARCH_FLAGS), in ARM
# mode as the kit builds it.
FLAGS="--target=armv7a-linux-androideabi21 -march=armv7-a -mfpu=neon -mfloat-abi=softfp
-marm -O1 -g -std=c++17 -I$S/common/android/include -I$S -I$S/third_party/lss -Wno-everything"

# shellcheck disable=SC2086
"$CXX" $FLAGS -fPIC -shared -Wl,--build-id=none -Wl,-soname,libtb32_bptest.so \
    "$ROOT/tests/hard/bptest.cc" $SRCS -static-libstdc++ -llog -o "$OUT/libtb32_bptest.so"
"$STRIP" --strip-debug "$OUT/libtb32_bptest.so"
# shellcheck disable=SC2086
"$CXX" $FLAGS -fPIE -pie -Wl,--build-id=none \
    "$ROOT/tests/hard/bptest.cc" $SRCS -static-libstdc++ -llog -o "$OUT/tb32-arm32-bptest"
"$STRIP" --strip-debug "$OUT/tb32-arm32-bptest"
python3 "$ROOT/tools/make_test_apk.py" --library "$OUT/libtb32_bptest.so" \
    --name libtb32_bptest.so --output "$OUT/tb32-bptest.apk"
ls -l "$OUT/libtb32_bptest.so" "$OUT/tb32-bptest.apk" "$OUT/tb32-arm32-bptest"
