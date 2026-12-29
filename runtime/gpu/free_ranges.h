#pragma once
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

namespace gpu {

// the unused ranges of a block of memory, handed out first fit
class FreeRanges {
public:
    FreeRanges() = default;
    explicit FreeRanges(uint64_t bytes) { free_[0] = bytes; }

    // where the range starts, the rest of the free range around it stays free; align is a power of two
    std::optional<uint64_t> Take(uint64_t bytes, uint64_t align) {
        for (auto it = free_.begin(); it != free_.end(); ++it) {
            uint64_t first = it->first;
            uint64_t end = first + it->second;
            uint64_t start = (first + align - 1) & ~(align - 1);
            if (start + bytes > end) continue;
            free_.erase(it);
            if (start > first) free_[first] = start - first;
            if (start + bytes < end) free_[start + bytes] = end - start - bytes;
            return start;
        }
        return std::nullopt;
    }

    // the range goes back, joined to its free neighbours
    void Give(uint64_t start, uint64_t bytes) {
        auto next = free_.lower_bound(start);
        if (next != free_.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == start) {
                start = prev->first;
                bytes += prev->second;
                free_.erase(prev);
            }
        }
        if (next != free_.end() && start + bytes == next->first) {
            bytes += next->second;
            free_.erase(next);
        }
        free_[start] = bytes;
    }

private:
    std::map<uint64_t, uint64_t> free_;  // start to size
};

}  // namespace gpu
