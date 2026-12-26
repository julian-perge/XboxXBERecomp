#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>

#include "core/log.h"
#include "kernel/kernel.h"

namespace fs = std::filesystem;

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

uint8_t g_guest[0x40000];
uint32_t g_last_handle = 0;

std::map<uint32_t, kernel::ObjectRef>& Handles() {
    static std::map<uint32_t, kernel::ObjectRef> handles;
    return handles;
}

std::map<std::string, kernel::KernelFn>& Exports() {
    static std::map<std::string, kernel::KernelFn> exports;
    return exports;
}

}  // namespace

namespace kernel {
uint8_t* g_base = g_guest;
void RegisterExport(uint32_t, const char* name, KernelFn fn) { Exports()[name] = fn; }
uint32_t NewHandle(ObjectRef object) {
    Handles()[g_last_handle += 4] = std::move(object);
    return g_last_handle;
}
ObjectRef FromHandle(uint32_t handle) { return Handles()[handle]; }
int32_t SetEvent(Object&) { return 0; }
int32_t ResetEvent(Object&) { return 0; }
Thread* Current() { return nullptr; }
void QueueApc(Thread&, uint32_t, uint32_t, uint32_t, uint32_t) {}
}  // namespace kernel

namespace {

constexpr uint32_t kStack = 0x1000, kAttributes = 0x2000, kName = 0x2010, kNameBytes = 0x2020, kIoStatus = 0x2200;
constexpr uint32_t kHandleOut = 0x2210, kBuffer = 0x10000;
constexpr uint32_t kGenericReadWrite = 0xC0000000, kOverwriteIf = 5, kSynchronous = 0x20, kHostBufferBytes = 4096;

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char* test, const char* what) {
    g_checks++;
    if (ok) return;
    g_failed++;
    std::printf("FAIL %s: %s\n", test, what);
}

uint32_t Call(const char* name, std::initializer_list<uint32_t> args) {
    X86Context context{};
    context.esp = kStack;
    uint32_t at = kStack + 4;
    for (uint32_t arg : args) {
        kernel::W32(at, arg);
        at += 4;
    }
    Exports().at(name)(context, g_guest);
    return context.eax;
}

uint32_t Create(const std::string& name, char partition = '1') {
    std::string path = std::string("\\Device\\Harddisk0\\Partition") + partition + "\\" + name;
    std::memcpy(g_guest + kNameBytes, path.c_str(), path.size() + 1);
    kernel::W16(kName, uint16_t(path.size()));
    kernel::W16(kName + 2, uint16_t(path.size() + 1));
    kernel::W32(kName + 4, kNameBytes);
    kernel::W32(kAttributes, 0);
    kernel::W32(kAttributes + 4, kName);
    uint32_t status =
        Call("NtCreateFile", {kHandleOut, kGenericReadWrite, kAttributes, kIoStatus, 0, 0, 0, kOverwriteIf, kSynchronous});
    return status == kernel::kSuccess ? kernel::R32(kHandleOut) : 0;
}

uint32_t WriteFromBuffer(uint32_t file, uint32_t bytes) {
    return Call("NtWriteFile", {file, 0, 0, 0, kIoStatus, kBuffer, bytes, 0});
}

void AnotherHandleSeesTheWholeWrite(const fs::path& partition) {
    const char* test = "another handle sees the whole write while the file is open";
    constexpr uint32_t kBytes = 5 * kHostBufferBytes + 43;
    uint32_t file = Create("save.bin");
    Check(file != 0, test, "create");
    std::memset(g_guest + kBuffer, 0x5A, kBytes);
    Check(WriteFromBuffer(file, kBytes) == kernel::kSuccess, test, "status");
    Check(kernel::R32(kIoStatus + 4) == kBytes, test, "written bytes");
    static uint8_t read[kBytes + 1];
    FILE* other = std::fopen((partition / "save.bin").string().c_str(), "rb");
    Check(other != nullptr, test, "open again");
    size_t seen = other ? std::fread(read, 1, sizeof(read), other) : 0;
    if (other) std::fclose(other);
    Check(seen == kBytes, test, "bytes that the other handle reads");
    Handles().erase(file);
}

void EachDriveWritesToItsFolder(const char* test, const fs::path& folder, const fs::path& data, const fs::path& cache) {
    kernel::MountDefaults((folder / "game").string(), data.string(), cache.string());
    const struct {
        char partition;
        fs::path drive;
    } drives[] = {{'1', data / "E"}, {'2', data / "C"}, {'3', cache / "X"}, {'4', cache / "Y"}, {'5', cache / "Z"}};
    for (const auto& [partition, drive] : drives) {
        uint32_t file = Create("drive.bin", partition);
        Check(file != 0 && fs::exists(drive / "drive.bin"), test, drive.string().c_str());
        Handles().erase(file);
    }
}

#ifdef __linux__
void FullDiskFailsTheWrite(const fs::path& partition) {
    const char* test = "a full disk fails the write that hits it";
    constexpr uint32_t kDiskFull = 0xC000007F;
    fs::create_symlink("/dev/full", partition / "full.bin");
    uint32_t file = Create("full.bin");
    Check(file != 0, test, "create");
    Check(WriteFromBuffer(file, 100) == kDiskFull, test, "status");
    Check(kernel::R32(kIoStatus + 4) == 0, test, "written bytes");
    Handles().erase(file);
}
#endif

}  // namespace

int main(int, char** argv) {
    fs::path folder = argv[1];
    fs::path partition = folder / "data" / "E";
    kernel::MountDefaults((folder / "game").string(), (folder / "data").string(), (folder / "data").string());
    AnotherHandleSeesTheWholeWrite(partition);
#ifdef __linux__
    FullDiskFailsTheWrite(partition);
#endif
    EachDriveWritesToItsFolder("without a data folder one folder holds every drive", folder, folder / "hdd", folder / "hdd");
    fs::path cache = folder / "given" / "cache" / "hdd";
    EachDriveWritesToItsFolder("a data folder keeps X, Y and Z in its cache", folder, folder / "given" / "hdd", cache);
    for (const char* drive : {"X", "Y", "Z"})
        Check(!fs::exists(folder / "given" / "hdd" / drive), "a data folder keeps X, Y and Z in its cache", drive);
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
