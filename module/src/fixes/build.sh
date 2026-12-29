#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Compiles the root module's Java fixes into one dex. libtb32_runtime.so carries it (../CMakeLists.txt runs
# this). The files from app/ are the container app's own, so both modes follow the same rules.
# Usage: build.sh <out .dex>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
app=$here/../../../app/src/main/java/dev/armbat
out=${1:?out .dex}
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}
bt=$sdk/build-tools/36.0.0
jar=$sdk/platforms/android-36/android.jar
for f in "$bt/d8" "$jar"; do
  [ -e "$f" ] || { echo "missing $f (sdkmanager \"build-tools;36.0.0\" \"platforms;android-36\")" >&2; exit 1; }
done

work=$out.work
rm -rf "$work"
mkdir -p "$work/classes"
javac --release 11 -Xlint:-options -classpath "$jar" -d "$work/classes" \
    "$here/java/dev/armbat/"*.java "$app/FpsLimit.java" "$app/FrameRates.java" "$app/GuestHttp.java" \
    "$app/GuestSurfaces.java" "$app/GuestWebView.java" "$app/OfflineNetwork.java" "$app/RateRetry.java" \
    "$app/SlowGame.java" "$app/ThreadWindows.java"
# API 34: the module's oldest Android.
"$bt/d8" --release --min-api 34 --lib "$jar" --output "$work" $(find "$work/classes" -name '*.class')
mv "$work/classes.dex" "$out"
rm -rf "$work"
