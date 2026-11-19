#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Builds the 64-bit WebView check APK (no native libraries) without Gradle.
# Usage: build.sh <out dir>   -> <out dir>/tb32-webview64.apk
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?out dir}"
out=$(cd "$1" && pwd)
sdk=${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}
bt=$sdk/build-tools/36.0.0
jar=$sdk/platforms/android-36/android.jar

rm -rf "$out/stage-wv64"
mkdir -p "$out/stage-wv64/classes" "$out/stage-wv64/apk"
javac --release 11 -classpath "$jar" -d "$out/stage-wv64/classes" \
    "$here/java/dev/throwback32/wv64/MainActivity.java"
"$bt/d8" --min-api 26 --lib "$jar" --output "$out/stage-wv64/apk" \
    $(find "$out/stage-wv64/classes" -name '*.class')
"$bt/aapt2" link -o "$out/stage-wv64/unsigned.apk" --manifest "$here/AndroidManifest.xml" -I "$jar" \
    --min-sdk-version 26 --target-sdk-version 35
(cd "$out/stage-wv64/apk" && "$bt/aapt" add -v "$out/stage-wv64/unsigned.apk" classes.dex)
"$bt/zipalign" -f -P 16 4 "$out/stage-wv64/unsigned.apk" "$out/stage-wv64/aligned.apk"
"$bt/apksigner" sign --ks "$HOME/.android/debug.keystore" --ks-pass pass:android --key-pass pass:android \
    --out "$out/tb32-webview64.apk" "$out/stage-wv64/aligned.apk"
"$bt/apksigner" verify "$out/tb32-webview64.apk"
echo "built $out/tb32-webview64.apk"
