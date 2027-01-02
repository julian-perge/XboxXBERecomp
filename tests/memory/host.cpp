#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <thread>

#include "core/log.h"
#include "kernel/memory.h"

namespace logx {
void Write(Level, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
    std::fputc('\n', stderr);
}
}  // namespace logx

namespace {

using mem::kPage;

constexpr uint32_t kBlock = 0x10000, kReadWrite = 4;
constexpr uint32_t kFree = 0x10000, kReserved = mem::kMemReserve, kCommitted = mem::kMemCommit;
constexpr uint32_t kUnableToFreeVm = 0xC000001A, kFreeVmNotAtBase = 0xC000009F, kMemoryNotAllocated = 0xC00000A0;

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char* test, const char* what) {
    g_checks++;
    if (ok) return;
    g_failed++;
    std::printf("FAIL %s: %s\n", test, what);
}

uint32_t Allocate(uint32_t base, uint32_t size, uint32_t type) {
    return mem::AllocateVirtual(base, size, type, kReadWrite) == 0 ? base : 0;
}

uint32_t Free(uint32_t base, uint32_t size, uint32_t type) { return mem::FreeVirtual(base, size, type); }

void Fill(uint32_t va, uint32_t size, uint8_t value) { std::memset(mem::Base() + va, value, size); }

bool Holds(uint32_t va, uint32_t size, uint8_t value) {
    for (uint32_t i = 0; i < size; i++)
        if (!mem::IsCommitted(va + i) || mem::Base()[va + i] != value) return false;
    return true;
}

bool Region(uint32_t va, uint32_t state, uint32_t alloc_base, uint32_t size) {
    mem::RegionInfo info;
    return mem::QueryVirtual(va, info) && info.state == state && info.alloc_base == alloc_base && info.size == size;
}

bool IsFree(uint32_t va) {
    mem::RegionInfo info;
    return mem::QueryVirtual(va, info) && info.state == kFree;
}

void ReleaseTail() {
    const char* test = "release the tail of a block";
    constexpr uint32_t kHalf = 0x80000;
    uint32_t block = Allocate(0, 2 * kHalf, mem::kMemReserve | mem::kMemCommit);
    Fill(block, 2 * kHalf, 0x5A);
    uint32_t base = block + kHalf, size = kHalf;
    Check(mem::FreeVirtual(base, size, mem::kMemRelease) == 0, test, "status");
    Check(base == block + kHalf && size == kHalf, test, "returned range");
    Check(Holds(block, kHalf, 0x5A), test, "the lower half keeps its data");
    Check(Region(block, kCommitted, block, kHalf), test, "the lower half is a block of its own size");
    Check(IsFree(block + kHalf), test, "the upper half is free");
    Check(Allocate(block + kHalf - kPage, 2 * kPage, mem::kMemCommit) == 0, test, "no commit past the new end");
    Check(Allocate(block + kHalf, kHalf, mem::kMemReserve | mem::kMemCommit) == block + kHalf, test,
          "the upper half can be allocated again");
    Check(Holds(block + kHalf, kHalf, 0), test, "the new upper half is zero");
    Check(Free(block, 0, mem::kMemRelease) == 0 && Free(block + kHalf, 0, mem::kMemRelease) == 0, test, "clean up");
}

void ReleaseHead() {
    const char* test = "release the head of a block";
    uint32_t block = Allocate(0, 2 * kBlock, mem::kMemReserve | mem::kMemCommit);
    Fill(block, 2 * kBlock, 0x3C);
    Check(Free(block, kBlock, mem::kMemRelease) == 0, test, "status");
    Check(IsFree(block), test, "the head is free");
    Check(Holds(block + kBlock, kBlock, 0x3C), test, "the rest keeps its data");
    Check(Region(block + kBlock, kCommitted, block + kBlock, kBlock), test, "the rest is a block");
    Check(Free(block + kBlock, 0, mem::kMemRelease) == 0, test, "the rest can be released by its new base");
}

void ReleaseOnePageInTheMiddle() {
    const char* test = "release one page in the middle";
    uint32_t block = Allocate(0, kBlock, mem::kMemReserve);
    Allocate(block, 7 * kPage, mem::kMemCommit);
    Fill(block, 7 * kPage, 0x77);
    Check(Free(block + 5 * kPage + 12, 100, mem::kMemRelease) == 0, test, "status");
    Check(Holds(block, 5 * kPage, 0x77), test, "the pages before it keep their data");
    Check(IsFree(block + 5 * kPage), test, "the page is free");
    Check(Holds(block + 6 * kPage, kPage, 0x77), test, "the page after it keeps its data");
    Check(Region(block + 6 * kPage, kCommitted, block + 6 * kPage, kPage), test, "the part after it is a block");
    Check(Region(block + 7 * kPage, kReserved, block + 6 * kPage, kBlock - 7 * kPage), test,
          "the part after it keeps its uncommitted pages");
    Check(Free(block, 0, mem::kMemRelease) == 0 && Free(block + 6 * kPage, 0, mem::kMemRelease) == 0, test, "clean up");
    Check(Allocate(block, kBlock, mem::kMemReserve) == block, test, "the three parts are one free range again");
    Free(block, 0, mem::kMemRelease);
}

void RangePastTheBlock(uint32_t type, const char* test) {
    uint32_t pair = Allocate(0, 2 * kBlock, mem::kMemReserve);
    Free(pair, 0, mem::kMemRelease);
    uint32_t block = Allocate(pair, kBlock, mem::kMemReserve | mem::kMemCommit);
    uint32_t next = Allocate(pair + kBlock, kBlock, mem::kMemReserve | mem::kMemCommit);
    Fill(block, kBlock, 0x11);
    Fill(next, kBlock, 0x22);
    Check(Free(block, 2 * kBlock, type) == kUnableToFreeVm, test, "status");
    Check(Free(block + kBlock - kPage, kPage + 1, type) == kUnableToFreeVm, test, "status one byte past the end");
    Check(Free(block + kPage, 0xFFFFFFFF, type) == kUnableToFreeVm, test, "status for an end past 4 GB");
    Check(Holds(block, kBlock, 0x11), test, "the block keeps its data");
    Check(Holds(next, kBlock, 0x22), test, "the next block keeps its data");
    Check(Free(block, 0, mem::kMemRelease) == 0 && Free(next, 0, mem::kMemRelease) == 0, test, "clean up");
}

void ReleaseWholeBlock() {
    const char* test = "release with size 0";
    uint32_t block = Allocate(0, 2 * kBlock, mem::kMemReserve | mem::kMemCommit);
    Fill(block, 2 * kBlock, 0x44);
    Check(Free(block + kPage, 0, mem::kMemRelease) == kFreeVmNotAtBase, test, "status past the first page");
    Check(Holds(block, 2 * kBlock, 0x44), test, "a refused release keeps the data");
    uint32_t base = block + 8, size = 0;
    Check(mem::FreeVirtual(base, size, mem::kMemRelease) == 0, test, "status in the first page");
    Check(base == block && size == 2 * kBlock, test, "returned range");
    Check(IsFree(block) && IsFree(block + kBlock), test, "the block is free");
    Check(Free(block, 0, mem::kMemRelease) == kMemoryNotAllocated, test, "status for memory that is free");
}

void Decommit() {
    const char* test = "decommit a part of a block";
    uint32_t block = Allocate(0, kBlock, mem::kMemReserve | mem::kMemCommit);
    Fill(block, kBlock, 0x66);
    Check(Free(block + 4 * kPage, 4 * kPage, mem::kMemDecommit) == 0, test, "status");
    Check(Holds(block, 4 * kPage, 0x66) && Holds(block + 8 * kPage, 8 * kPage, 0x66), test, "the other pages keep their data");
    Check(Region(block + 4 * kPage, kReserved, block, 4 * kPage), test, "the range stays reserved");
    Check(Allocate(block + 4 * kPage, 4 * kPage, mem::kMemCommit) == block + 4 * kPage, test, "commit again");
    Check(Holds(block + 4 * kPage, 4 * kPage, 0), test, "the pages are zero after a new commit");
    Check(Free(block, 0, mem::kMemRelease) == 0, test, "clean up");
}

void ReadBesideAFree() {
    const char* test = "read a block while another thread frees and commits it";
    uint32_t block = Allocate(0, kBlock, mem::kMemReserve | mem::kMemCommit);
    std::atomic<bool> stop{false};
    std::thread guest([&] {
        while (!stop) {
            Free(block, 0, mem::kMemRelease);
            Allocate(block, kBlock, mem::kMemReserve | mem::kMemCommit);
        }
    });
    static uint8_t copy[kBlock];
    int read = 0, refused = 0;
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < end) (mem::Read(block, kBlock, copy) ? read : refused)++;
    stop = true;
    guest.join();
    Check(read > 0 && refused > 0, test, "the reads met the block both committed and free");
    Free(block, 0, mem::kMemRelease);
}

}  // namespace

int main() {
    if (!mem::Init()) return 1;
    ReleaseTail();
    ReleaseHead();
    ReleaseOnePageInTheMiddle();
    RangePastTheBlock(mem::kMemRelease, "release past the end of the block");
    RangePastTheBlock(mem::kMemDecommit, "decommit past the end of the block");
    ReleaseWholeBlock();
    Decommit();
    ReadBesideAFree();
    const auto before = mem::Query();
    const auto failed = mem::AllocSystem(0x7ffffff0, 64);
    mem::LeaveOut(failed, 0x1000);
    Check(!failed && mem::Query().available_pages == before.available_pages, "failed ring allocation", "free-page count stays unchanged");
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
