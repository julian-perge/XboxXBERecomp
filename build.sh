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
echo "      $(clang++ --version | head -n 1): $(command -v clang++)"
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

built_from() {
    local game sdk changes="without changes" every_change="--porcelain --untracked-files=all --ignore-submodules=none"
    game="$(git rev-parse --verify HEAD 2>/dev/null)" || return 0
    sdk="$(git -C "$SDK" rev-parse --verify HEAD 2>/dev/null)" || return 0
    if [ -n "$(git status ${every_change} 2>&1; git -C "$SDK" status ${every_change} 2>&1)" ]; then changes="with changes"; fi
    printf 'built from commit %s with sdk %s\nbuilt from a checkout %s\n' "$game" "$sdk" "$changes"
}

built_files() {
    local name library_suffix=".so" hash="shasum -a 256"
    case "$(uname -s)" in
        Darwin) library_suffix=".dylib" ;;
        MINGW*|MSYS*) library_suffix=".dll" ;;
    esac
    if command -v sha256sum >/dev/null 2>&1; then hash="sha256sum"; fi
    for name in "${GAME_EXE}${EXE_SUFFIX}" "${GAME_EXE}${library_suffix}"; do
        if [ -f "${OUT}/${name}" ]; then printf 'built %s %s\n' "$(${hash} < "${OUT}/${name}" | cut -d ' ' -f 1)" "$name"; fi
    done
}

echo "[2/3] XDK symbols"
echo "      CMake configures first, which takes minutes on the first build ..."
BUILT_WITH="${OUT}/built_with.txt"
BUILT_FROM="$(built_from)"
START_OF_BUILT_FROM=$'\nbuilt from '
COMPILERS="$(for tool in clang clang++; do command -v "$tool"; "$tool" --version; done)"
LAST_BUILT_WITH="$(cat "$BUILT_WITH" 2>/dev/null || true)"
FRESH=""
if [ "${LAST_BUILT_WITH%%"$START_OF_BUILT_FROM"*}" != "$COMPILERS" ]; then
    if [ -f "${OUT}/.ninja_log" ]; then
        echo "      the last build had another compiler, or did not name it, so all of it is built again"
    fi
    rm -f "${OUT}/.ninja_log" "${OUT}/host-tools/.ninja_log"
    if [ -f "${OUT}/CMakeCache.txt" ]; then FRESH="--fresh"; fi
fi
cmake --preset "${PRESET}" ${FRESH} > /dev/null
printf '%s\n' "$COMPILERS" > "$BUILT_WITH"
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
if [ -n "$BUILT_FROM" ] && [ "$(built_from)" = "$BUILT_FROM" ]; then printf '%s\n%s\n' "$BUILT_FROM" "$(built_files)" >> "$BUILT_WITH"; fi

echo
echo "  ${GAME_TITLE} built."
echo "  ${OUT}/${GAME_EXE}${EXE_SUFFIX}"
echo
