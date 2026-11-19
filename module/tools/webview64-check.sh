#!/bin/bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# The module must leave 64-bit apps as they are. This starts the 64-bit WebView check app
# (testapp/webview64, package dev.throwback32.wv64, installed beforehand) and prints one line:
#   webview64: PASS|FAIL <why> | <the app's own log line> | maps arm64=<n> arm32=<n> | 32-bit-lib errors=<n>
# PASS needs: the app logged PASS (64-bit process, WebView ran JavaScript), its process maps WebView's 64-bit
# library and no 32-bit one, and no "is 32-bit instead of 64-bit" line in logcat since the start.
# Usage: SERIAL=... webview64-check.sh   (the caller holds the phone lock). Exit 0 on PASS.
# Changes on the phone: starts and force-stops dev.throwback32.wv64. Nothing else.
set -u
S=${SERIAL:?set SERIAL}
P=dev.throwback32.wv64
A() { adb -s "$S" "$@" < /dev/null; }

A shell pm path "$P" 2>/dev/null | grep -q '^package:' || { echo "webview64: FAIL check app $P not installed"; exit 1; }
A shell am force-stop "$P"
t=$(A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r')
A shell am start -W -n "$P/.MainActivity" > /dev/null
line=""
for _ in $(seq 20); do
    line=$(A logcat -d -v brief -T "$t" -s tb32wv64:I 2>/dev/null | tr -d '\r' | grep -m1 -E 'PASS|FAIL')
    [ -n "$line" ] && break
    sleep 1
done
pid=$(A shell pidof "$P" | tr -d '\r')
maps=""
[ -n "$pid" ] && maps=$(A shell su -c "cat /proc/${pid%% *}/maps" 2>/dev/null | tr -d '\r' | awk '{ print $6 }' | sort -u |
    grep -iE 'webview|monochrome|trichrome')
# The provider's code sits inside its APK, so the markers are the shared RELRO file and the provider's oat folder.
arm64=$(grep -cE 'libwebviewchromium64\.relro|/oat/arm64/|/lib/arm64/' <<< "$maps")
arm32=$(grep -cE 'libwebviewchromium32\.relro|/oat/arm/|/lib/arm/' <<< "$maps")
bad=$(A logcat -d -T "$t" 2>/dev/null | grep -c 'instead of 64-bit')
A shell am force-stop "$P"

why=""
[[ $line == *PASS* ]] || why="${why}no PASS from the app; "
[ "$arm64" -ge 1 ] || why="${why}no 64-bit WebView library mapped; "
[ "$arm32" = 0 ] || why="${why}32-bit WebView library mapped; "
[ "$bad" = 0 ] || why="${why}32-bit library errors in logcat; "
verdict=PASS; [ -n "$why" ] && verdict="FAIL ${why%; }"
echo "webview64: $verdict | ${line:-no line} | maps arm64=$arm64 arm32=$arm32 | 32-bit-lib errors=$bad"
[ -z "$why" ]
