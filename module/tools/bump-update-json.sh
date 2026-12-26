#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Rewrites module/update.json for a release. Run it with the release zip's version, then commit and push.
# Usage: bump-update-json.sh <version> <versionCode> <app version> [update.json path]
#   e.g. bump-update-json.sh 0.2.6 8 0.1.8
# The zip is the asset throwback32-<version>.zip (build-zip.sh's name) of the GitHub release v<app version>.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
version=${1:?version, like 0.2.2}
code=${2:?versionCode, an integer higher than the last one}
app=${3:?app version of the release, like 0.1.8}
file=${4:-$here/../update.json}
case $version in *[!0-9.]* | '' | .* | *. | *..*) echo "bad version: $version" >&2; exit 1 ;; esac
case $app in *[!0-9.]* | '' | .* | *. | *..*) echo "bad app version: $app" >&2; exit 1 ;; esac
case $code in *[!0-9]* | '' | 0*) echo "bad versionCode: $code" >&2; exit 1 ;; esac
tmp=$file.tmp
cat > "$tmp" <<JSON
{
  "version": "$version",
  "versionCode": $code,
  "zipUrl": "https://github.com/Khang5687/throwback32/releases/download/v$app/throwback32-$version.zip",
  "changelog": "https://raw.githubusercontent.com/Khang5687/throwback32/main/module/CHANGELOG.md"
}
JSON
mv "$tmp" "$file"
echo "wrote $file: $version ($code)"
echo "also set version=$version and versionCode=$code in module/ksu/module.prop, add a CHANGELOG.md entry"
