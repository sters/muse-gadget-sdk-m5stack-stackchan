#!/usr/bin/env bash
# Sets up the ESP-IDF build environment inside WSL (Ubuntu 24.04 tested),
# entirely in your home directory: no sudo. Safe to run again; it skips what's
# already there.
#
#   bash scripts/wsl/setup.sh
#
# Installs:
#   uv and its Python 3.12   ~/.local/bin, ~/.local/share/uv (Ubuntu's own
#                            python3 has no venv module without sudo)
#   ESP-IDF v6.0.3           ~/esp/esp-idf-v6.0.3, tools in ~/.espressif
#   ccache                   ~/.local/bin/ccache, 10 GB cache
set -euo pipefail

IDF_VERSION=${IDF_VERSION:-v6.0.3}
IDF_DIR=${IDF_DIR:-$HOME/esp/esp-idf-$IDF_VERSION}
IDF_TARGETS=${IDF_TARGETS:-esp32s3}
PYTHON_VERSION=${PYTHON_VERSION:-3.12}
CCACHE_VERSION=${CCACHE_VERSION:-4.11.3}
CCACHE_MAX_SIZE=${CCACHE_MAX_SIZE:-10G}
BIN=$HOME/.local/bin

step() { printf '\n== %s\n' "$*"; }

step "Checking the system packages"
missing=()
for cmd in git rsync curl tar xz; do
    command -v "$cmd" >/dev/null || missing+=("$cmd")
done
if ! ldconfig -p 2>/dev/null | grep -q libusb-1.0; then
    missing+=(libusb-1.0-0)
fi
if ((${#missing[@]})); then
    echo "Missing: ${missing[*]}. Install them once with sudo, then run this again:"
    echo "  sudo apt-get update && sudo apt-get install -y git rsync curl tar xz-utils libusb-1.0-0"
    exit 1
fi
echo "ok"

mkdir -p "$BIN"
export PATH="$BIN:$PATH"

step "uv and Python $PYTHON_VERSION"
if ! command -v uv >/dev/null; then
    curl -LsSf https://astral.sh/uv/install.sh | env UV_NO_MODIFY_PATH=1 sh
fi
uv python install "$PYTHON_VERSION"
PYTHON=$(UV_PYTHON_PREFERENCE=only-managed uv python find "$PYTHON_VERSION")
echo "python: $PYTHON"

step "ESP-IDF $IDF_VERSION"
if [ ! -d "$IDF_DIR/.git" ]; then
    mkdir -p "$(dirname "$IDF_DIR")"
    git clone --depth 1 --branch "$IDF_VERSION" --recursive --shallow-submodules \
        https://github.com/espressif/esp-idf.git "$IDF_DIR"
else
    echo "already at $IDF_DIR ($(git -C "$IDF_DIR" describe --tags 2>/dev/null || echo unknown))"
fi
# install.sh builds its venv with whatever python3 comes first on PATH.
PATH="$(dirname "$PYTHON"):$PATH" "$IDF_DIR/install.sh" "$IDF_TARGETS"

step "ccache $CCACHE_VERSION"
if ! "$BIN/ccache" --version 2>/dev/null | grep -q "version $CCACHE_VERSION"; then
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    name="ccache-$CCACHE_VERSION-linux-x86_64"
    curl -LsSf "https://github.com/ccache/ccache/releases/download/v$CCACHE_VERSION/$name.tar.xz" -o "$tmp/ccache.tar.xz"
    tar -xJf "$tmp/ccache.tar.xz" -C "$tmp"
    install -m 755 "$tmp/$name/ccache" "$BIN/ccache"
fi
"$BIN/ccache" --max-size="$CCACHE_MAX_SIZE" >/dev/null
"$BIN/ccache" --version | head -1

step "Done"
echo "Build with:  bash scripts/wsl/build.sh            (in WSL)"
echo "        or:  scripts\\wsl\\build.ps1               (in Windows PowerShell, also flashes)"
