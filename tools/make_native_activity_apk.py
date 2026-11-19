#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Packages one ARMv7 library as a NativeActivity app the container can import.

Unlike make_test_apk.py this writes a real binary manifest (aapt2 link against
android.jar), so the container's package import and launch path see an ordinary
app: android.app.NativeActivity with android.app.lib_name pointing at the
library, hasCode=false, armeabi-v7a only. The result is zip-aligned and signed
with the given keystore (the SDK debug keystore by default).

Usage:
  make_native_activity_apk.py --library libtb32_vkclear.so --package \
      dev.throwback32.vkclear --output tb32-vkclear-activity.apk \
      [--sdk ~/Android/Sdk] [--build-tools 36.0.0] [--platform android-36]
"""

import argparse
import os
import subprocess
import sys
import tempfile
import zipfile

MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="{package}" android:versionCode="1" android:versionName="1.0">
    <uses-feature android:name="android.hardware.vulkan.version" android:version="0x400000"
        android:required="false" />
    <application android:label="{label}" android:hasCode="false"
        android:extractNativeLibs="true">
        <activity android:name="android.app.NativeActivity" android:exported="true"
            android:configChanges="orientation|keyboardHidden|screenSize">
            <meta-data android:name="android.app.lib_name" android:value="{lib_name}" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
"""


def run(command: list[str]) -> None:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        raise SystemExit(f"failed: {' '.join(command)}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--library", required=True, help="ARMv7 lib<name>.so to package")
    parser.add_argument("--package", required=True, help="application id")
    parser.add_argument("--label", help="launcher label (default: the package)")
    parser.add_argument("--output", required=True, help="APK to write")
    parser.add_argument("--sdk", default=os.path.expanduser("~/Android/Sdk"))
    parser.add_argument("--build-tools", default="36.0.0")
    parser.add_argument("--platform", default="android-36")
    parser.add_argument("--keystore", default=os.path.expanduser("~/.android/debug.keystore"))
    parser.add_argument("--keystore-pass", default="android")
    args = parser.parse_args()

    library = os.path.basename(args.library)
    if not (library.startswith("lib") and library.endswith(".so")):
        raise SystemExit(f"{library}: expected lib<name>.so")
    lib_name = library[3:-3]
    tools = os.path.join(args.sdk, "build-tools", args.build_tools)
    android_jar = os.path.join(args.sdk, "platforms", args.platform, "android.jar")

    with tempfile.TemporaryDirectory() as work:
        manifest = os.path.join(work, "AndroidManifest.xml")
        with open(manifest, "w", encoding="utf-8") as handle:
            handle.write(MANIFEST.format(package=args.package, label=args.label or args.package,
                                         lib_name=lib_name))
        linked = os.path.join(work, "linked.apk")
        run([os.path.join(tools, "aapt2"), "link", "--manifest", manifest, "-I", android_jar,
             "--min-sdk-version", "24", "--target-sdk-version", "34", "-o", linked])
        with zipfile.ZipFile(linked, "a") as apk:
            apk.write(args.library, f"lib/armeabi-v7a/{library}", zipfile.ZIP_DEFLATED)
        aligned = os.path.join(work, "aligned.apk")
        run([os.path.join(tools, "zipalign"), "-f", "-p", "4", linked, aligned])
        run([os.path.join(tools, "apksigner"), "sign", "--ks", args.keystore,
             "--ks-pass", f"pass:{args.keystore_pass}", "--out", args.output, aligned])
    print(f"{args.output}: {args.package}, NativeActivity lib_name={lib_name}")


if __name__ == "__main__":
    main()
