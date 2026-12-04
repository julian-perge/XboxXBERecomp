#pragma once
#include <cstdlib>
#include <filesystem>

// diagnostics switched on by environment variables, read once
namespace diag {

// XBE_PERF set: perf log lines once a second, in a release build too, and in a debug build the read-backs named
inline bool Perf() {
    static const bool on = std::getenv("XBE_PERF") != nullptr;
    return on;
}

// XBE_NO_STATE_DIRTY set: the render thread's recorder compares all draw state after the simple states with what it
// sent on every draw, and a pixel shader constant marks all the simple states, as before the Direct3D layer marked
// each write. It shows what the marks save.
inline bool NoStateDirty() {
    static const bool on = std::getenv("XBE_NO_STATE_DIRTY") != nullptr;
    return on;
}

// XBE_STATE_VERIFY set: the recorder compares all draw state on every draw and logs a change that no mark covered,
// which is a write to the state that did not mark it
inline bool StateVerify() {
    static const bool on = std::getenv("XBE_STATE_VERIFY") != nullptr;
    return on;
}

// XBE_NO_DRAW_REUSE set: the Vulkan and Direct3D 12 renderers set all the state of every draw and upload its constants
// again, as if the draw before it had set nothing. It shows what the reuse between draws saves.
inline bool NoDrawReuse() {
    static const bool on = std::getenv("XBE_NO_DRAW_REUSE") != nullptr;
    return on;
}

// XBE_NO_SHADER_CACHE set and not 0: the Vulkan renderer neither reads nor writes shadercache/ beside the executable
inline bool NoShaderCache() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_NO_SHADER_CACHE");
        return v && *v && *v != '0';
    }();
    return on;
}

// XBE_CAPTURE_DIR: where F3 saves a frame, empty: F3 does not capture
inline const std::filesystem::path& CaptureDir() {
    static const std::filesystem::path dir = [] {
#ifdef _WIN32
        const wchar_t* v = _wgetenv(L"XBE_CAPTURE_DIR");
#else
        const char* v = std::getenv("XBE_CAPTURE_DIR");
#endif
        return v ? std::filesystem::path(v) : std::filesystem::path();
    }();
    return dir;
}

}  // namespace diag
