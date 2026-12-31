#!/usr/bin/env bash
set -euo pipefail

CONFIG_RULE="${4:-}"
case "$CONFIG_RULE" in
    keep|symbols) ;;
    *)
        echo "usage: build.sh <folder of the game> <program> <title> keep|symbols [preset]" >&2
        echo "  keep     leaves a config/game.toml that is there alone" >&2
        echo "  symbols  writes config/game.toml again while it has no [symbols]" >&2
        exit 2
        ;;
esac
SDK="$(cd "$(dirname "$0")" && pwd)"
GAME_EXE="$2"
GAME_TITLE="$3"
GAME_XBE="default.xbe"
case "$(uname -s)" in
    Darwin) HOST_PRESET="macos-release" ;;
    MINGW*|MSYS*) HOST_PRESET="mingw-release" ;;
    *) HOST_PRESET="linux-release" ;;
esac
PRESET="${5:-${HOST_PRESET}}"
OUT="out/build/${PRESET}"
EXE_SUFFIX=""
cd "$1"

config_stays() {
    case "$CONFIG_RULE" in
        keep) [ -f config/game.toml ] ;;
        symbols) grep -q '^\[symbols\]' config/game.toml 2>/dev/null ;;
    esac
}

echo
echo "  ${GAME_TITLE} - build (${PRESET})"
echo "  ================================================"
echo

if [ ! -f "assets/${GAME_XBE}" ]; then
    echo "  Put the full game files in the assets folder first:" >&2
    echo "    $(pwd)/assets" >&2
    echo "  It needs ${GAME_XBE} with the game's folders beside it." >&2
    exit 1
fi

echo "[1/3] Toolchain"
TOOLS="clang clang++ cmake ninja"
INSTALL="Install clang, cmake and ninja, then run this again."
case "$(uname -s)" in
    MINGW*|MSYS*)
        if [ "${MSYSTEM:-}" != "UCRT64" ]; then
            echo "  Run this from the MSYS2 UCRT64 shell (MSYSTEM is '${MSYSTEM:-}')." >&2
            exit 1
        fi
        TOOLS="${TOOLS} ld.lld llvm-dlltool"
        INSTALL="Run: pacman -S --needed mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-lld mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja"
        EXE_SUFFIX=".exe"
        ;;
esac
MISSING=""
for tool in ${TOOLS}; do
    command -v "$tool" >/dev/null 2>&1 || MISSING="${MISSING} ${tool}"
done
if [ -n "$MISSING" ]; then
    echo "  missing:${MISSING}" >&2
    echo "  ${INSTALL}" >&2
    exit 1
fi
clang++ --version | head -n 1
if [ "$(uname -s)" = "Darwin" ]; then
    BREW_PREFIX="$(brew --prefix 2>/dev/null || true)"
    MISSING=""
    for lib in libvulkan.dylib libMoltenVK.dylib; do
        [ -n "$BREW_PREFIX" ] && [ -e "${BREW_PREFIX}/lib/${lib}" ] || MISSING="${MISSING} ${lib}"
    done
    if [ -n "$MISSING" ]; then
        echo "  missing:${MISSING}" >&2
        echo "  Run: brew install vulkan-loader molten-vk" >&2
        exit 1
    fi
fi

echo "[2/3] XDK symbols"
cmake --preset "${PRESET}" > /dev/null
if config_stays; then
    echo "      config/game.toml already present"
else
    cmake --build --preset "${PRESET}" --target xbe_symbols > /dev/null
    mkdir -p config
    "${OUT}/xbe_symbols" "assets/${GAME_XBE}" "${SDK}/xdk" --library "${GAME_EXE}.dll" --out config/game.toml
fi

echo "[3/3] Game code"
echo "      first build recompiles ${GAME_XBE}, expect a long build ..."
cmake --build --preset "${PRESET}"

echo
echo "  ${GAME_TITLE} built."
echo "  ${OUT}/${GAME_EXE}${EXE_SUFFIX}"
echo
