#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Tests the root module's Java fixes on the PC: builds the dex (src/fixes/build.sh), then runs the file that
# installs it on the phone (src/runtime/java_fixes.cpp) in a JVM and does what a game does (java-fixes/Game.java):
# a listed game is taken from http to https when its server sends it there, one that plays offline hears of no
# network, and nothing else changes, for it or for any other app.
# Needs a JDK (11 or later), g++ and the Android SDK and NDK. Usage: java-fixes-test.sh [work dir]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=${1:-$(mktemp -d)}
mkdir -p "$work/fixes" "$work/game"
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}
android=$sdk/platforms/android-36/android.jar
ndk=${ANDROID_NDK_ROOT:-$sdk/ndk/29.0.13113456}
app=$root/app/src/main/java/dev/armbat
jdk=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")

sh "$root/module/src/fixes/build.sh" "$work/fixes.dex"
# The same sources for the JVM, with this folder's Log in place of android.jar's, which only throws.
javac -nowarn -d "$work/fixes" -classpath "$android" "$here/java-fixes/android/util/Log.java" \
    "$root/module/src/fixes/java/dev/armbat/"*.java "$app/FpsLimit.java" "$app/FrameRates.java" "$app/GuestHttp.java" \
    "$app/GuestSurfaces.java" "$app/GuestWebView.java" "$app/OfflineNetwork.java" "$app/RateRetry.java" \
    "$app/SlowGame.java" "$app/ThreadWindows.java"
javac -nowarn -d "$work/game" "$here/java-fixes/Game.java" "$here/java-fixes/dalvik/system/InMemoryDexClassLoader.java" \
    "$here/java-fixes/android/net/"*.java "$here/java-fixes/android/os/"*.java \
    "$here/java-fixes/android/view/"*.java
# The NDK's jni.h: the calls sit at the same places in the JVM's table.
g++ -std=c++20 -Wall -Wextra -I"$root/runtime/host/include" \
    -DARMBAT_NDK_JNI_H="\"$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/jni.h\"" \
    -o "$work/java-fixes-test" "$here/java-fixes/main.cpp" "$root/module/src/runtime/java_fixes.cpp" \
    "$root/runtime/src/jni/platform_windows.cpp" -I"$root/runtime/include" -L"$jdk/lib/server" -Wl,-rpath,"$jdk/lib/server" -ljvm -pthread

# The https server's own certificate, for this run.
rm -f "$work/server.p12"
keytool -genkeypair -alias server -keyalg EC -dname CN=localhost -ext san=dns:localhost,ip:127.0.0.1 -validity 2 \
    -storetype PKCS12 -storepass tb32test -keystore "$work/server.p12" 2>/dev/null

bad=0
# run <package> <has the http fix> <dex loads> <60 fps switch, 0: never touched> <the game's FPSLimit afterwards>
#     [1: plays offline]
run() {
  rm -rf "$work/files"
  mkdir -p "$work/files"
  TB32_TEST_KEYS="$work/server.p12" "$work/java-fixes-test" "$work/fixes.dex" "$work/game" "$work/fixes:$android" \
      "$1" "$2" "$3" "$work/files" "$4" "$5" "${6:-0}" || bad=1
}
run com.gameloft.android.ANMP.GloftA8HM 1 1 0 30
run com.gameloft.android.ANMP.GloftA8HM 1 1 60 60
run com.gameloft.android.ANMP.GloftA8HM 1 1 30 30
run com.example.game 0 0 60 30
run com.gameloftish.game 0 0 0 30
run com.example.game 0 1 60 30 1
run com.gameloft.android.ANMP.GloftA8HM 1 1 60 60 1
TB32_BLOCKED=1 run com.fingersoft.hillclimb 0 1 0 30 1
run com.fingersoft.hillclimb 0 1 0 30
run com.fingersoft.hillclimbx 0 0 0 30
# On this JVM there is no ActivityThread: a fix that cannot be installed must leave the app as it was.
run it.greenaddress.cordova 0 1 0 30
[ "$bad" = 0 ] && echo "java-fixes: PASS" || echo "java-fixes: FAIL"
exit "$bad"
