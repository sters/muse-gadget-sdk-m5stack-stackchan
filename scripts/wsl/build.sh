#!/usr/bin/env bash
# Builds a StackChan firmware inside WSL. The repository can stay on the
# Windows side (/mnt/c/...): it's copied to ext4 first, because ESP-IDF over
# /mnt/c is I/O-bound and many times slower. Only changed files are copied, and
# the copy's build directories, sdkconfig and fetched SDK are kept between runs.
#
#   bash scripts/wsl/build.sh [-p PROJECT] [-B BUILD_DIR] [ACTION] [-- IDF_ARGS...]
#
#   -p PROJECT    the project inside the repository: . (default, the plain
#                 StackChan firmware) or examples/my-stackchan
#   -B BUILD_DIR  build directory, relative to the project (default: build)
#   ACTION        idf.py action: build (default), menuconfig, reconfigure,
#                 fullclean, size, ...
#   IDF_ARGS      passed to idf.py, e.g. -- -DSTACKCHAN_SDK_REF=<commit>
#
# Environment: STACKCHAN_WORK (default ~/stackchan-build) is where the copy
# lives, IDF_DIR the ESP-IDF checkout (default ~/esp/esp-idf-v6.0.3).
# The last line it prints is the build directory's path, for flashing.
set -euo pipefail

project=. build=build action=build
while (($#)); do
    case $1 in
        -p) project=$2; shift 2 ;;
        -B) build=$2; shift 2 ;;
        --) shift; break ;;
        -h|--help) sed -n '2,19p' "$0"; exit 0 ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) action=$1; shift ;;
    esac
done

src=$(cd "$(dirname "$0")/../.." && pwd)
work=${STACKCHAN_WORK:-$HOME/stackchan-build}/$(basename "$src")
IDF_DIR=${IDF_DIR:-$HOME/esp/esp-idf-v6.0.3}

if [ ! -f "$IDF_DIR/export.sh" ]; then
    echo "No ESP-IDF at $IDF_DIR: run scripts/wsl/setup.sh first" >&2
    exit 1
fi

mkdir -p "$work"
# -a keeps mtimes so ninja and ccache see unchanged files as unchanged.
# Excluded paths on the copy survive --delete: they belong to the WSL builds.
rsync -a --delete \
    --exclude='/.git/' --exclude='/.muse-sdk/' --exclude='build*/' \
    --exclude='managed_components/' --exclude='dependencies.lock' --exclude='__pycache__/' \
    "$src/" "$work/"

export IDF_CCACHE_ENABLE=1
export PATH="$HOME/.local/bin:$PATH"
. "$IDF_DIR/export.sh" >/dev/null

cd "$work/$project"
idf.py -B "$build" -DIDF_TARGET=esp32s3 "$@" "$action"
echo "$(pwd)/$build"
