#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Rewrites module/update.json for a release. Run it with the release zip's version, then commit and push.
# Usage: bump-update-json.sh <version> <versionCode> [update.json path]
#   e.g. bump-update-json.sh 0.2.2 4
# The zip is the GitHub release asset module-v<version>/throwback32-<version>.zip (build-zip.sh's name).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
version=${1:?version, like 0.2.2}
code=${2:?versionCode, an integer higher than the last one}
file=${3:-$here/../update.json}
case $version in *[!0-9.]* | '' | .* | *. | *..*) echo "bad version: $version" >&2; exit 1 ;; esac
case $code in *[!0-9]* | '' | 0*) echo "bad versionCode: $code" >&2; exit 1 ;; esac
tmp=$file.tmp
cat > "$tmp" <<JSON
{
  "version": "$version",
  "versionCode": $code,
  "zipUrl": "https://github.com/Khang5687/throwback32/releases/download/module-v$version/throwback32-$version.zip",
  "changelog": "https://raw.githubusercontent.com/Khang5687/throwback32/main/module/CHANGELOG.md"
}
JSON
mv "$tmp" "$file"
echo "wrote $file: $version ($code)"
echo "also set version=$version and versionCode=$code in module/ksu/module.prop, add a CHANGELOG.md entry"
