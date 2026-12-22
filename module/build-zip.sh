#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Packs the KernelSU module zip from ksu/ and the built binaries.
# Usage: build-zip.sh <cmake build dir> <out dir>
#   -> <out dir>/throwback32-<version>.zip (version from ksu/module.prop) and its .sha256
# The cmake build dir is the repo's Android arm64 build (cmake --preset arm64 -> build/arm64); build the three
# targets first: ninja -C build/arm64 tb32nb tb32_launcher tb32_runtime
set -eu
here=$(cd "$(dirname "$0")" && pwd)
build=${1:?cmake build dir (build/arm64)}
out=${2:?out dir}
ndk=${ANDROID_NDK_ROOT:-$HOME/Android/Sdk/ndk/29.0.13113456}
bin=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
mod=$build/tb32-module
version=$(sed -n 's/^version=//p' "$here/ksu/module.prop")
[ -n "$version" ] || { echo "no version in ksu/module.prop" >&2; exit 1; }
zip=$out/throwback32-$version.zip

for f in tb32_launcher tb32_slot libtb32nb.so libtb32_runtime.so; do
  [ -f "$mod/$f" ] || { echo "missing $mod/$f (build it first)" >&2; exit 1; }
done
# The runtime must export only its table (src/runtime/tb32_runtime.map).
exports=$("$bin/llvm-nm" -D --defined-only "$mod/libtb32_runtime.so" | awk '{ print $3 }')
[ "$exports" = tb32_runtime_v1 ] || { echo "libtb32_runtime.so exports more than tb32_runtime_v1" >&2; exit 1; }

rm -rf "$out/zip-stage"
mkdir -p "$out/zip-stage/bin"
cp "$here/ksu/"* "$out/zip-stage/"
"$bin/llvm-strip" --strip-unneeded -o "$out/zip-stage/bin/tb32_launcher" "$mod/tb32_launcher"
"$bin/llvm-strip" --strip-unneeded -o "$out/zip-stage/bin/tb32_slot" "$mod/tb32_slot"
# --strip-debug keeps .symtab: the runtime's crash handler names host frames with it.
"$bin/llvm-strip" --strip-debug -o "$out/zip-stage/bin/libtb32_runtime.so" "$mod/libtb32_runtime.so"
"$bin/llvm-strip" --strip-unneeded -o "$out/zip-stage/bin/libtb32nb.so" "$mod/libtb32nb.so"
if grep -r -i -l -E 'integrity box|root phantom|fateh7|professorroot|resusfs|zygisk floating|zeromount|fakelook1337|superpupermodule' "$out/zip-stage" >/dev/null 2>&1; then
  echo "a file matches the KernelSU-Next risk catalog" >&2
  exit 1
fi
rm -f "$zip" "$zip.sha256"
python3 - "$out/zip-stage" "$zip" <<'EOF'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as z:
    for root, _, files in os.walk(src):
        for name in sorted(files):
            path = os.path.join(root, name)
            z.write(path, os.path.relpath(path, src))
EOF
(cd "$out" && sha256sum "$(basename "$zip")" > "$(basename "$zip").sha256")
ls -la "$zip" "$out/zip-stage/bin"
cat "$zip.sha256"
