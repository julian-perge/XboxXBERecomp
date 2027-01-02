#include <chrono>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>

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

uint32_t Call(const char* name, std::initializer_list<uint32_t> args, uint32_t stack = kStack) {
    X86Context context{};
    context.esp = stack;
    uint32_t at = stack + 4;
    for (uint32_t arg : args) {
        kernel::W32(at, arg);
        at += 4;
    }
    Exports().at(name)(context, g_guest);
    return context.eax;
}

void SetName(const std::string& path, uint32_t root = 0) {
    std::memcpy(g_guest + kNameBytes, path.c_str(), path.size() + 1);
    kernel::W16(kName, uint16_t(path.size()));
    kernel::W16(kName + 2, uint16_t(path.size() + 1));
    kernel::W32(kName + 4, kNameBytes);
    kernel::W32(kAttributes, root);
    kernel::W32(kAttributes + 4, kName);
}

uint32_t CreateFileStatus(uint32_t disposition, uint32_t options = 0) {
    return Call("NtCreateFile", {kHandleOut, kGenericReadWrite, kAttributes, kIoStatus, 0, 0, 0, disposition,
                                 kSynchronous | options});
}

uint32_t Create(const std::string& name, char partition = '1') {
    SetName(std::string("\\Device\\Harddisk0\\Partition") + partition + "\\" + name);
    return CreateFileStatus(kOverwriteIf) == kernel::kSuccess ? kernel::R32(kHandleOut) : 0;
}

uint32_t WriteFromBuffer(uint32_t file, uint32_t bytes) {
    return Call("NtWriteFile", {file, 0, 0, 0, kIoStatus, kBuffer, bytes, 0});
}

uint32_t RenameOpenFile(uint32_t source, const char* target) {
    SetName(target);
    kernel::W32(kName - 8, 0);
    kernel::W32(kName - 4, 0);
    return Call("NtSetInformationFile", {source, kIoStatus, kName - 8, 16, 10});
}

void ExtractedDiscIsReadOnly(const fs::path& game, const fs::path& data) {
    const char* test = "the extracted disc is read only";
    constexpr uint32_t kOpen = 1, kCreate = 2, kOpenIf = 3, kDeleteOnClose = 0x1000;
    auto file = game / "disc.bin";
    std::ofstream(file, std::ios::binary) << "original";
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(24));
    auto date = fs::last_write_time(file);
    auto folder_date = fs::last_write_time(game);
    SetName("D:\\disc.bin");
    for (uint32_t disposition : {kOpen, kOpenIf}) {
        Check(CreateFileStatus(disposition) == kernel::kSuccess, test, "open existing with write access");
        uint32_t h = kernel::R32(kHandleOut);
        Check(Call("NtReadFile", {h, 0, 0, 0, kIoStatus, kBuffer, 8, 0}) == kernel::kSuccess &&
                  !std::memcmp(g_guest + kBuffer, "original", 8), test, "read");
        Check(WriteFromBuffer(h, 1) == kernel::kAccessDenied, test, "write");
        kernel::W32(kBuffer, kBuffer + 8);
        Check(Call("NtWriteFileGather", {h, 0, 0, 0, kIoStatus, kBuffer, 1, 0}) == kernel::kAccessDenied, test, "gather");
        Handles().erase(h);
    }
    SetName("\\Device\\CdRom0\\DISC.BIN");
    Check(Call("NtOpenFile", {kHandleOut, kGenericReadWrite, kAttributes, kIoStatus, 0, kSynchronous}) == kernel::kSuccess,
          test, "open by device");
    uint32_t h = kernel::R32(kHandleOut);
    Check(WriteFromBuffer(h, 1) == kernel::kAccessDenied, test, "write after NtOpenFile");
    kernel::W64(kBuffer, 1);
    for (uint32_t cls : {19, 20, 13})
        Check(Call("NtSetInformationFile", {h, kIoStatus, kBuffer, 8, cls}) == kernel::kAccessDenied, test, "resize or delete");
    Check(RenameOpenFile(h, "D:\\moved") == kernel::kAccessDenied, test, "rename from disc");
    Handles().erase(h);

    uint32_t cache = Create("cache.bin", '5');
    Check(WriteFromBuffer(cache, 8) == kernel::kSuccess, test, "write to Z");
    Check(RenameOpenFile(cache, "D:\\incoming") == kernel::kAccessDenied, test, "rename into disc");
    Handles().erase(cache);
    Check(fs::exists(data / "Z/cache.bin") && fs::file_size(data / "Z/cache.bin") == 8, test, "cache size");

    SetName("D:\\disc.bin");
    for (uint32_t disposition : {0, 2, 4, 5})
        Check(CreateFileStatus(disposition) == kernel::kAccessDenied, test, "replace existing");
    Check(CreateFileStatus(kOpen, kDeleteOnClose) == kernel::kAccessDenied, test, "delete on close");
    Check(Call("NtOpenFile", {kHandleOut, kGenericReadWrite, kAttributes, kIoStatus, 0, kDeleteOnClose}) ==
              kernel::kAccessDenied, test, "open to delete");
    Check(Call("NtDeleteFile", {kAttributes}) == kernel::kAccessDenied, test, "delete by name");

    SetName("D:\\");
    Check(CreateFileStatus(kOpen, 1) == kernel::kSuccess, test, "open disc root");
    uint32_t root = kernel::R32(kHandleOut);
    SetName("new", root);
    Check(CreateFileStatus(kOpen) == kernel::kObjectNameNotFound, test, "missing file");
    Check(CreateFileStatus(kCreate, 1) == kernel::kAccessDenied, test, "make directory");
    for (uint32_t disposition : {0, 2, 3, 5})
        Check(CreateFileStatus(disposition) == kernel::kAccessDenied, test, "create relative to disc");
    Handles().erase(root);

    std::ifstream input(file, std::ios::binary);
    Check(std::string(std::istreambuf_iterator<char>(input), {}) == "original", test, "unchanged bytes");
    Check(fs::exists(file) && fs::last_write_time(file) == date, test, "unchanged file date");
    Check(fs::last_write_time(game) == folder_date, test, "unchanged directory date");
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
    constexpr char kRenamed[] = "\\Device\\Harddisk0\\Partition1\\renamed.bin";
    std::atomic<bool> start{false};
    bool queries_ok = true;
    std::thread queries([&] {
        constexpr uint32_t iosb = 0x3200, out = 0x3300, stack = 0x3000;
        while (!start.load()) std::this_thread::yield();
        for (int i = 0; i < 128; ++i) {
            queries_ok &= Call("NtFlushBuffersFile", {file, iosb}, stack) == kernel::kSuccess;
            queries_ok &= Call("NtQueryInformationFile", {file, iosb, out, 24, 5}, stack) == kernel::kSuccess;
            queries_ok &= kernel::R64(out + 8) == kBytes;
        }
    });
    start = true;
    bool renamed = true;
    for (int i = 0; i < 63; ++i)
        renamed &= RenameOpenFile(file, i % 2 == 0 ? kRenamed : "\\Device\\Harddisk0\\Partition1\\save.bin") ==
                   kernel::kSuccess;
    queries.join();
    Check(renamed, test, "rename while open");
    Check(queries_ok, test, "concurrent flush and size query across renames");
    Check(!fs::exists(partition / "save.bin") && fs::exists(partition / "renamed.bin"), test, "rename changed the path");
    Check(WriteFromBuffer(file, 1) == kernel::kSuccess, test, "existing handle writes after rename");
    Handles().erase(file);

    SetName(kRenamed);
    constexpr uint32_t kGenericRead = 0x80000000, kEndOfFileInformation = 20;
    Check(Call("NtOpenFile", {kHandleOut, kGenericRead, kAttributes, kIoStatus, 0, kSynchronous}) == kernel::kSuccess,
          test, "open renamed file for read");
    uint32_t reader = kernel::R32(kHandleOut);
    kernel::W64(kBuffer, 1);
    Check(Call("NtSetInformationFile", {reader, kIoStatus, kBuffer, 8, kEndOfFileInformation}) == kernel::kAccessDenied,
          test, "read-only handle cannot truncate");
    Handles().erase(reader);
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
    ExtractedDiscIsReadOnly(folder / "game", folder / "data");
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
