#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <vector>

#include "gpu/free_ranges.h"

using namespace gpu;

namespace {

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s\n", what);
}

// ---------------------------------------------------------------- free ranges

constexpr uint64_t kBlock = 4096;

struct Taken {
    uint64_t start, bytes;
};

// what a map of the block says: the first aligned start with enough unused bytes after it
std::optional<uint64_t> FirstFit(const std::vector<bool>& used, uint64_t bytes, uint64_t align) {
    for (uint64_t start = 0; start + bytes <= used.size(); start += align) {
        uint64_t n = 0;
        while (n < bytes && !used[start + n]) n++;
        if (n == bytes) return start;
    }
    return std::nullopt;
}

void TestFreeRanges() {
    std::mt19937 rng(1);
    FreeRanges free(kBlock);
    std::vector<bool> used(kBlock);
    std::vector<Taken> taken;
    bool as_the_map = true;
    int took = 0, full = 0;
    for (int step = 0; step < 20000; step++) {
        if (!taken.empty() && rng() % 100 < 48) {
            size_t i = rng() % taken.size();
            Taken t = taken[i];
            taken.erase(taken.begin() + long(i));
            free.Give(t.start, t.bytes);
            for (uint64_t b = 0; b < t.bytes; b++) used[t.start + b] = false;
            continue;
        }
        uint64_t bytes = 1 + rng() % 300, align = 1ull << rng() % 8;
        std::optional<uint64_t> want = FirstFit(used, bytes, align), got = free.Take(bytes, align);
        as_the_map &= got == want;
        if (!got) {
            full++;
            continue;
        }
        took++;
        for (uint64_t b = 0; b < bytes; b++) used[*got + b] = true;
        taken.push_back({*got, bytes});
    }
    Check(as_the_map, "each range is the first aligned one that fits, and none overlaps another");
    Check(took > 5000 && full > 100, "the block was both used and full in the random steps");
    for (const Taken& t : taken) free.Give(t.start, t.bytes);
    Check(free.Take(kBlock, 1) == 0u, "the whole block is one range again when everything went back");
    Check(!free.Take(1, 1), "a block that is taken whole has nothing left");
    Check(!FreeRanges().Take(1, 1), "a block without memory has nothing to give");
}

}  // namespace

int main() {
    TestFreeRanges();
    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
