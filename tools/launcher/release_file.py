"""Which file of a release RecompLauncher takes for a system: a port of `pick` in its
src-tauri/src/assets.rs at 54c8697, for x64 on Windows and Linux and for Apple silicon.

tests/launcher_file/release-file-cases.json is the launcher's own list of cases for this rule.
"""

import plistlib
import re
from xml.parsers.expat import ExpatError

OS_WORDS = {
    "windows": {"windows", "win", "win64", "win32", "win10", "msvc", "pc"},
    "linux": {"linux", "appimage", "ubuntu", "debian", "steamdeck", "deck"},
    "macos": {"macos", "mac", "osx", "darwin", "apple", "dmg", "universal"},
}
ARM64 = {"arm64", "aarch64", "arm"}
ARM32 = {"armhf", "armhfp", "armel", "armv6", "armv7", "armv7l", "armv7hl"}
X64 = {"x64", "amd64", "win64", "64bit"}

ENDINGS = {
    ".tar.gz": "tar",
    ".tgz": "tar",
    ".tar.xz": "tar",
    ".txz": "tar",
    ".tar.zst": "tar",
    ".tzst": "tar",
    ".zip": "zip",
    ".7z": "7z",
    ".rar": "rar",
    ".appimage": "appimage",
    ".exe": "exe",
    ".msi": "msi",
    ".dmg": "dmg",
}
KIND_SCORE = {
    "windows": {"zip": 12, "7z": 10, "exe": 6, "rar": 4, "msi": 2},
    "linux": {"appimage": 14, "tar": 12, "zip": 8, "7z": 4, "rar": 4},
    "macos": {"zip": 12, "7z": 4, "rar": 4, "dmg": -20},
}

NOT_A_BUILD_ENDINGS = (".sha256", ".sig", ".asc", ".pdb")
NOT_A_BUILD = set(
    """
    symbols debugsymbols debugsyms pdb debug dbg source sources src devel toolchain toolchains
    """.split()
)
DEPENDENCY = re.compile(
    r"llvm-mingw|mingw-w64|msys2-|w64devkit|vulkansdk|vulkan-sdk|fidelityfx-sdk|dxsdk|winlibs-"
    r"|clang\+llvm-|(?:llvm|cmake)-[0-9]|ninja-(?:linux|win|mac)|(?:cmake|ninja)\.zip$"
)
TOOL_WORDS = set(
    """
    config configure settings setting options xlate translate translator shader shaders compiler
    compile deps patcher patch extractor extract converter convert dumper packer unpacker server
    dedicated relay benchmark configurator keygen sdk
    """.split()
)
TOOL_ENDINGS = ("tool", "tools", "bktr")
BESIDE_THE_GAME = {
    "server",
    "dedicated",
    "srv",
    "editor",
    "tools",
    "toolkit",
    "sdk",
    "modkit",
    "devkit",
}

OTHER_PLATFORM_ENDINGS = (".apk", ".ipa", ".nro", ".vpk", ".pkg", ".nsp", ".xci", ".nsz", ".xcz")
OTHER_PLATFORMS = set(
    """
    switch switch2 nx nsp xci nro android apk aab ios ipa ps4 ps5 vita psp 3ds wiiu wii xbox vpk
    """.split()
)
VERSION = re.compile(r"(?:^|[^a-z0-9])(?:v?[0-9]+(?:\.[0-9]+)+|v[0-9]+)")


def app_executable(plist: bytes) -> str:
    """The file name in Contents/MacOS, for both a zip and an unpacked app."""
    try:
        info = plistlib.loads(plist)
    except (ValueError, ExpatError, TypeError, IndexError, OverflowError) as error:
        raise ValueError("cannot read Info.plist") from error
    name = info.get("CFBundleExecutable") if isinstance(info, dict) else None
    if not isinstance(name, str) or name in ("", ".", "..") or any(c in name for c in "/\\\0"):
        raise ValueError("Info.plist needs a file name in CFBundleExecutable")
    return name


def words(name: str) -> set[str]:
    return set(re.findall("[a-z0-9]+", re.sub("x86[_-]64", "x64", name.lower())))


def kind(name: str) -> str | None:
    return next((k for ending, k in ENDINGS.items() if name.lower().endswith(ending)), None)


def not_a_build(name: str) -> bool:
    low = name.lower()
    return bool(
        low.endswith(NOT_A_BUILD_ENDINGS) or words(name) & NOT_A_BUILD or DEPENDENCY.match(low)
    )


def for_other_platform(name: str) -> bool:
    low = name.lower()
    version = VERSION.search(low)
    return low.endswith(OTHER_PLATFORM_ENDINGS) or bool(
        version and words(low[version.end() :]) & OTHER_PLATFORMS
    )


def score(name: str, system: str) -> int | None:
    """How well the name fits the system. None: the launcher never takes the file there."""
    has = words(name)
    file_kind = kind(name)
    points = KIND_SCORE[system].get(file_kind)
    if system == "windows" and file_kind == "tar" and has & {"windows", "win", "win64", "win32"}:
        points = 4
    mine, other = (ARM64, X64) if system == "macos" else (X64, ARM64)
    names_system = bool(has & OS_WORDS[system])
    names_another = any(has & listed for listed in OS_WORDS.values()) and not names_system
    other_processor = has & ARM32 or (has & other and not has & mine)
    if (
        points is None
        or names_another
        or other_processor
        or not_a_build(name)
        or for_other_platform(name)
    ):
        return None
    return (
        points
        + 50 * names_system
        + 20 * bool(has & mine)
        - 40 * ("flatpak" in has)
        - 15 * bool(has & {"setup", "installer", "install"})
        - 5 * ("playtest" in has)
        - 60 * bool(has & BESIDE_THE_GAME)
    )


def without_tools(names: list[str], release: list[str]) -> list[str]:
    """The names that no tool word marks. A word in every build of the release is the game's name."""
    builds = [words(name) for name in release if kind(name) and not not_a_build(name)]
    shared = set.intersection(*builds) if builds else set()

    def tool(word: str) -> bool:
        return word in TOOL_WORDS or word.endswith(TOOL_ENDINGS)

    return [name for name in names if not any(tool(word) for word in words(name) - shared)]


def matching(names: list[str], pattern: str) -> list[str]:
    def like(pattern: str, name: str) -> bool:
        wild = {"*": ".*", "?": "."}
        return bool(
            re.fullmatch("".join(wild.get(c, re.escape(c)) for c in pattern.lower()), name.lower())
        )

    def one_separator(text: str) -> str:
        return re.sub("[._ ]", "-", text)

    def shape(text: str) -> str:
        return re.sub("[0-9]+", "0", text.lower())

    exact = [name for name in names if like(pattern, name)]
    loose = exact or [name for name in names if like(one_separator(pattern), one_separator(name))]
    if loose or re.search("[*?]", pattern):
        return loose
    return [name for name in names if shape(name) == shape(pattern)]


def without_copies(names: list[str]) -> list[str]:
    """One name for each file that was uploaded with and without its version, the versioned one."""

    def parts(name: str) -> tuple[bool, str]:
        split = re.split("[-_ ]", name)
        rest = [part for part in split if not re.fullmatch(r"[vV]?[0-9.]*[0-9][0-9.]*", part)]
        return len(rest) < len(split), "-".join(rest).lower()

    kept: list[str] = []
    for name in names:
        versioned, rest = parts(name)
        copy = next(
            (i for i, other in enumerate(kept) if parts(other) == (not versioned, rest)), None
        )
        if copy is None:
            kept.append(name)
        elif versioned:
            kept[copy] = name
    return kept


def best(names: list[str], system: str, pattern: str | None = None) -> list[str]:
    """The files of a release that fit the system best, more than one when they are equal."""

    def top(names: list[str]) -> list[str]:
        scores = {name: points for name in names if (points := score(name, system)) is not None}
        return [name for name in scores if scores[name] == max(scores.values())]

    if pattern:
        named = matching(names, pattern)
        found = top(without_tools(named, names) or named)
        if found or not named:
            return found
    return top(without_tools(names, names))


def pick(names: list[str], system: str, pattern: str | None = None) -> str | None:
    """The file of a release that the launcher takes for windows, linux or macos.

    `pattern` is the file name of the listing. Of equal files it takes the last one in `names`.
    """
    return next(reversed(without_copies(best(names, system, pattern))), None)
