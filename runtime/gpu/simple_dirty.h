#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "gpu/state.h"

// The blocks of State the title wrote since the render thread was last sent them, a bit per 64 bytes, so the render
// thread's recorder does not compare all of State on every draw (render_thread.cpp, SendState). Only a Direct3D layer
// that marks every write sets g_simple_tracked; a title's own copy that does not mark keeps the whole compare. The
// marks are plain words, like the State they describe: a title that sets state on one thread while it draws on another
// has to hold its own lock.
namespace gpu {

constexpr size_t kStateBlock = 64;
constexpr size_t kStateBlocks = (sizeof(State) + kStateBlock - 1) / kStateBlock;
constexpr uint32_t kSimplePiece = kStateBlock / sizeof(uint32_t);  // simple states in a block
inline std::array<uint64_t, (kStateBlocks + 63) / 64> g_state_dirty = [] {
    std::array<uint64_t, (kStateBlocks + 63) / 64> all;
    all.fill(~0ull);
    return all;
}();
inline bool g_simple_tracked = false;

// bytes were written at offset in State
inline void MarkState(size_t offset, size_t bytes) {
    if (!bytes) return;
    for (size_t b = offset / kStateBlock, last = (offset + bytes - 1) / kStateBlock; b <= last; b++)
        g_state_dirty[b / 64] |= 1ull << (b % 64);
}

// State::simple[index] was written. simple is the first member of State, which render_thread.cpp checks.
inline void MarkSimple(uint32_t index) { MarkState(index * sizeof(uint32_t), sizeof(uint32_t)); }

inline void MarkAllSimple() { MarkState(0, sizeof(State::simple)); }

inline void MarkAllState() { g_state_dirty.fill(~0ull); }

}  // namespace gpu
