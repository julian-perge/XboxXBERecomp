#pragma once
#include <atomic>
#include <cstdlib>
#include <filesystem>

// diagnostics switched on by environment variables, read once but for NoStateDirty and NoDrawReuse
namespace diag {

// XBE_PERF set: perf log lines once a second, in a release build too, and in a debug build the read-backs named; also
// "perf: late frame N: guest G ms, present P ms" for each swap whose guest work and present take more than 1.5 frames
// of the frame cap, 25 ms with none (D3DDevice_Swap)
inline bool Perf() {
    static const bool on = std::getenv("XBE_PERF") != nullptr;
    return on;
}

// XBE_NO_STATE_DIRTY set: the render thread's recorder compares all draw state after the simple states with what it
// sent on every draw, and a pixel shader constant marks all the simple states, as before the Direct3D layer marked
// each write. It shows what the marks save. A test can also turn it on and off while the game runs, to measure both
// ways on the same frames: with XBE_PERF, it is on in each second that starts while the capture folder holds a file
// named no_state_dirty (gpu::LogPerf).
inline std::atomic<bool>& NoStateDirtySwitch() {
    static std::atomic<bool> on{std::getenv("XBE_NO_STATE_DIRTY") != nullptr};
    return on;
}
inline bool NoStateDirty() { return NoStateDirtySwitch().load(std::memory_order_relaxed); }

// XBE_STATE_VERIFY set: the recorder compares all draw state on every draw and logs a change that no mark covered,
// which is a write to the state that did not mark it
inline bool StateVerify() {
    static const bool on = std::getenv("XBE_STATE_VERIFY") != nullptr;
    return on;
}

// XBE_NO_DRAW_REUSE set: the Vulkan and Direct3D 12 renderers set all the state of every draw and upload its constants
// again, as if the draw before it had set nothing. It shows what the reuse between draws saves. The file
// no_draw_reuse in the capture folder turns it on and off like no_state_dirty.
inline std::atomic<bool>& NoDrawReuseSwitch() {
    static std::atomic<bool> on{std::getenv("XBE_NO_DRAW_REUSE") != nullptr};
    return on;
}
inline bool NoDrawReuse() { return NoDrawReuseSwitch().load(std::memory_order_relaxed); }

// XBE_NO_SHADER_CACHE set and not 0: the Vulkan and Direct3D 12 renderers neither read nor write shadercache/
// beside the executable
inline bool NoShaderCache() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_NO_SHADER_CACHE");
        return v && *v && *v != '0';
    }();
    return on;
}

inline bool Bridge() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_BRIDGE");
        return v && *v && *v != '0';
    }();
    return on;
}

inline bool UnattendedStart() {
    static const bool on = std::getenv("XBE_SKIP_LAUNCHER") != nullptr;
    return on;
}

inline bool CapturePresent() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_CAPTURE_PRESENT");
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
