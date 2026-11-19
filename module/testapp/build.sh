#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Builds the 32-bit test APK (armeabi-v7a only, one JNI method) without Gradle.
# Usage: build.sh <out dir>   -> <out dir>/tb32-nbtest.apk
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?out dir}"
out=$(cd "$1" && pwd)
sdk=${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}
ndk=${ANDROID_NDK_ROOT:-$sdk/ndk/29.0.13113456}
bt=$sdk/build-tools/36.0.0
jar=$sdk/platforms/android-36/android.jar
cc=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi21-clang

rm -rf "$out/stage"
mkdir -p "$out/stage/classes" "$out/stage/apk/lib/armeabi-v7a"
"$cc" -shared -fPIC -O2 -Wall -o "$out/stage/apk/lib/armeabi-v7a/libtb32hello.so" "$here/jni/tb32hello.c"
javac --release 11 -classpath "$jar" -d "$out/stage/classes" \
    "$here/java/dev/throwback32/nbtest/MainActivity.java"
"$bt/d8" --min-api 24 --lib "$jar" --output "$out/stage/apk" \
    $(find "$out/stage/classes" -name '*.class')
"$bt/aapt2" link -o "$out/stage/unsigned.apk" --manifest "$here/AndroidManifest.xml" -I "$jar" \
    --min-sdk-version 24 --target-sdk-version 35
(cd "$out/stage/apk" && "$bt/aapt" add -v "$out/stage/unsigned.apk" classes.dex lib/armeabi-v7a/libtb32hello.so)
"$bt/zipalign" -f -P 16 4 "$out/stage/unsigned.apk" "$out/stage/aligned.apk"
"$bt/apksigner" sign --ks "$HOME/.android/debug.keystore" --ks-pass pass:android --key-pass pass:android \
    --out "$out/tb32-nbtest.apk" "$out/stage/aligned.apk"
"$bt/apksigner" verify "$out/tb32-nbtest.apk"
echo "built $out/tb32-nbtest.apk"
