#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "gpu/build_threads.h"
#include "gpu/free_ranges.h"
#include "gpu/pipeline_list.h"
#include "gpu/shader_files.h"

using namespace gpu;
namespace fs = std::filesystem;

namespace {

int checks = 0;
int failures = 0;

void Check(bool ok, const char* what) {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s\n", what);
}

void TestSharedBuild() {
    constexpr int rounds = 1000, readers = 8;
    std::array<int, readers> results{};
    std::barrier gate(readers + 1);
    std::barrier entering_get(readers + 1);
    Build<int>* current = nullptr;
    std::vector<std::thread> threads;
    for (int i = 0; i < readers; ++i) {
        threads.emplace_back([&, i] {
            for (int round = 0; round < rounds; ++round) {
                gate.arrive_and_wait();
                (void)entering_get.arrive();
                results[i] = current->Get();
                gate.arrive_and_wait();
            }
        });
    }
    auto start = std::chrono::steady_clock::now();
    for (int round = 1; round <= rounds; ++round) {
        std::atomic<int> calls{0};
        Build<int> build([&] {
            ++calls;
            entering_get.arrive_and_wait();
            return round;
        });
        current = &build;
        gate.arrive_and_wait();
        gate.arrive_and_wait();
        Check(calls == 1, "only one reader builds the result");
        for (int result : results) Check(result == round, "every reader gets this round's result");
    }
    auto elapsed = std::chrono::steady_clock::now() - start;
    for (auto& thread : threads) thread.join();
    printf("%d readers, %d rounds in %.3f s\n", readers, rounds, std::chrono::duration<double>(elapsed).count());
    Check(elapsed < std::chrono::seconds(1), "all rounds finish in under a second");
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

// ---------------------------------------------------------------- pipeline list

PsoKey Key(uint32_t n) {
    PsoKey k;
    std::memset(&k, 0, sizeof(k));
    k.vs = n;
    k.zslope = float(n) / 2;
    k.sprite = n % 2;
    return k;
}

std::vector<PsoKey> Keys(uint32_t first, uint32_t end) {
    std::vector<PsoKey> keys;
    for (uint32_t n = first; n < end; n++) keys.push_back(Key(n));
    return keys;
}

bool Same(const std::vector<PsoKey>& a, const std::vector<PsoKey>& b) {
    return a.size() == b.size() && (a.empty() || !std::memcmp(a.data(), b.data(), a.size() * sizeof(PsoKey)));
}

fs::path OnlyFile(const fs::path& dir) {
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir)) files.push_back(e.path());
    return files.size() == 1 ? files[0] : fs::path();
}

void TestListFile(const fs::path& dir) {
    Check(ReadPipelineList(dir / "none").empty(), "a folder without a list gives no pipelines");
    WritePipelineList(dir, Keys(0, 5));
    Check(Same(ReadPipelineList(dir), Keys(0, 5)), "the list comes back as it was written, in its order");
    WritePipelineList(dir, Keys(3, 5));
    Check(Same(ReadPipelineList(dir), Keys(3, 5)), "a second write replaces the list");

    fs::path file = OnlyFile(dir);
    std::vector<uint8_t> good;
    if (!ReadWholeFile(file, good)) return Check(false, "the list is one file in the folder");
    bool refused = true;
    for (size_t at = 0; at < good.size(); at++) {
        std::vector<uint8_t> bad = good;
        bad[at] ^= 0x10;
        WriteWholeFile(file, bad.data(), bad.size(), nullptr, 0);
        refused &= ReadPipelineList(dir).empty();
    }
    Check(refused, "a list with one changed byte gives no pipelines, whichever byte it is");
    refused = true;
    for (size_t bytes : {size_t(0), size_t(1), good.size() / 4, good.size() / 2, good.size() - sizeof(PsoKey), good.size() - 1}) {
        WriteWholeFile(file, good.data(), bytes, nullptr, 0);
        refused &= ReadPipelineList(dir).empty();
    }
    Check(refused, "a list that was cut short gives no pipelines");
    WriteWholeFile(file, good.data(), good.size(), nullptr, 0);
    Check(Same(ReadPipelineList(dir), Keys(3, 5)), "the undamaged file still reads");
}

void TestMostRecent() {
    std::vector<PsoKey> used = {Key(7), Key(2), Key(9)}, earlier = {Key(1), Key(2), Key(3), Key(7)};
    std::vector<PsoKey> want = {Key(7), Key(2), Key(9), Key(1), Key(3)};
    Check(Same(MostRecentPipelines(used, earlier), want), "this run's pipelines come first, then the others, each once");
    Check(Same(MostRecentPipelines({}, earlier), earlier), "a run that drew nothing keeps the list");
    uint32_t most = uint32_t(kPipelinesListed);
    std::vector<PsoKey> kept = MostRecentPipelines(Keys(5000, 5010), Keys(0, most));
    std::vector<PsoKey> full = Keys(5000, 5010), rest = Keys(0, most - 10);
    full.insert(full.end(), rest.begin(), rest.end());
    Check(Same(kept, full), "a full list drops the pipelines that were not needed for the longest time");
    Check(MostRecentPipelines(Keys(0, most + 50), {}).size() == most, "a run with more pipelines than fit keeps the first");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    TestSharedBuild();
    TestFreeRanges();
    TestListFile(fs::path(argv[1]));
    TestMostRecent();
    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
