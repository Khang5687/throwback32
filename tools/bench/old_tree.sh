#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# The tree the speed work is measured against, ready to build on an aarch64
# machine: commit 4ffb9d8 with the host build of commit 56e864c, which is the
# first that builds there, and nothing else of what came between. 56e864c
# touches only build files and the stand-ins for liblog and libandroid.
#
#   tools/bench/old_tree.sh <folder>
#
# Needs the network; run it in a clone of the repository.
set -euo pipefail

folder=$1
old=4ffb9d89c45d725d135147918bc25dc04d3f4f18
host_build=56e864cc063dbb2dd2b1871822aeeeb796eb7468

git cat-file -e "$old^{commit}" 2>/dev/null || git fetch -q --no-tags --depth=1 origin "$old"
git cat-file -e "$host_build^^{commit}" 2>/dev/null || git fetch -q --no-tags --depth=2 origin "$host_build"
git worktree add --detach "$folder" "$old"
git diff --binary "$host_build^" "$host_build" -- \
    CMakeLists.txt CMakePresets.json runtime tests/CMakeLists.txt | git -C "$folder" apply
git -C "$folder" submodule update --init --recursive --depth 1
