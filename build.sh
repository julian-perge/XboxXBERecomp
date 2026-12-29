#!/usr/bin/env bash
# The Linux and macOS build. It mirrors build.bat: configure, write config/game.toml with
# xbe_symbols on the first run, then build the game. An argument names another preset.
set -euo pipefail
cd "$(dirname "$0")"

GAME_TITLE="Another Title"
GAME_XBE="default.xbe"
GAME_EXE="Game"
case "$(uname -s)" in
    Darwin) HOST_PRESET=macos-release ;;
    *) HOST_PRESET=linux-release ;;
esac
PRESET="${1:-${HOST_PRESET}}"
OUT="out/build/${PRESET}"

echo "  ${GAME_TITLE} - build (${PRESET})"
if [ ! -f "assets/${GAME_XBE}" ]; then
    echo "  Put the full game files in $(pwd)/assets first. It needs ${GAME_XBE}." >&2
    exit 1
fi
for tool in clang clang++ cmake ninja; do
    command -v "$tool" >/dev/null || { echo "  ${tool} is not on PATH." >&2; exit 1; }
done

echo "[1/2] XDK symbols"
cmake --preset "${PRESET}" >/dev/null
if ! grep -q '^\[symbols\]' config/game.toml 2>/dev/null; then
    cmake --build --preset "${PRESET}" --target xbe_symbols >/dev/null
    "${OUT}/xbe_symbols" "assets/${GAME_XBE}" "$(cat "${OUT}/sdk_dir.txt")/xdk" --library "${GAME_EXE}.dll" --out config/game.toml
fi

echo "[2/2] Game code"
cmake --build --preset "${PRESET}"
echo "  ${OUT}/${GAME_EXE}"
