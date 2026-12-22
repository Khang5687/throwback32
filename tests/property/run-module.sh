#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Runs the Python property tests of the root module and the phone tools (module_*.py). No NDK and no phone.
# Usage: run-module.sh [name]...    names without module_ and .py (default: all)
# module_boots needs what module/tools/fakeenv-test.sh needs (bubblewrap, BusyBox). Exit status: 0 when all passed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
names=("$@")
if [ $# -eq 0 ]; then
    for file in "$here"/module_*.py; do
        name=$(basename "$file" .py)
        [ "$name" = module_common ] || names+=("${name#module_}")
    done
fi
failed=0
for name in "${names[@]}"; do
    start=$SECONDS
    python3 "$here/module_$name.py"
    status=$?
    [ $status -eq 0 ] || failed=1
    echo "== $name: exit $status, $((SECONDS - start)) s"
done
exit $failed
