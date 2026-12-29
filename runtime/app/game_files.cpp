// The game in assets: its files, or a disc image (.iso) with this executable's xbe on it. The xbe must be the one
// this executable was recompiled from; another release's would run its own data under this code.
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <memory>
#include <string_view>

#include "app/app.h"
#include "app/message.h"
#ifndef _WIN32
#include "core/host.h"
#endif
#include "core/log.h"
#include "image_symbols.h"
#include "kernel/crypto.h"
#include "kernel/disc.h"
#include "xbe/xbe.h"

extern const char kImageSha1[];  // the xbe recompiled into this executable, written by CMake

namespace app {

namespace {

namespace fs = std::filesystem;

// assets beside the exe or in any folder above it (the build output)
fs::path FindAssets() {
    auto dir = ExeDir();
    std::error_code ec;
    for (int i = 0; i < 6; i++) {
        if (fs::is_directory(dir / "assets", ec)) return dir / "assets";
        if (!dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    return {};
}

#ifdef XBE_STAND_IN
constexpr bool kStandIn = true;
#else
constexpr bool kStandIn = false;
#endif

// the xbe this executable was recompiled from, or another release of it with its own config
bool Runs(const std::string& sha) {
    if (sha == kImageSha1) return true;
    if (kStandIn) return false;
    for (auto& [xbe, release] : kGame.releases)
        if (std::string_view(xbe) == IMAGE_XBE && sha == release) return true;
    return false;
}

bool ReadHostFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

#ifndef _WIN32
// A disc names the file DEFAULT.XBE or default.xbe, and a file system that tells the two apart needs the name as it is
// in the folder.
fs::path FindXbe(const fs::path& assets) {
    auto same = [](std::string a, std::string_view b) {
        return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                          [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
    };
    std::error_code ec;
    for (auto& e : fs::directory_iterator(assets, ec))
        if (same(e.path().filename().string(), IMAGE_XBE)) return e.path();
    return assets / IMAGE_XBE;
}
#endif

std::string TitleOf(const std::vector<uint8_t>& xbe) {
    xbe::Image image;
    std::string error;
    if (!image.Parse(xbe, error)) return {};
    size_t at = size_t(image.cert - image.base) + 12;
    std::string title;
    for (size_t i = 0; i < 40 && at + i * 2 + 1 < xbe.size(); i++) {
        uint32_t c = uint32_t(xbe[at + i * 2]) | uint32_t(xbe[at + i * 2 + 1]) << 8;
        if (!c) break;
        if (c < 0x80) {
            title += char(c);
        } else if (c < 0x800) {
            title += char(0xC0 | c >> 6);
            title += char(0x80 | (c & 0x3F));
        } else {
            title += char(0xE0 | c >> 12);
            title += char(0x80 | (c >> 6 & 0x3F));
            title += char(0x80 | (c & 0x3F));
        }
    }
    return title;
}

bool HasDiscExtension(const fs::path& path) {
    std::wstring ext = path.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
    return ext == L".iso" || ext == L".xiso";
}

fs::path XbeIn(const fs::path& dir) {
#ifdef _WIN32
    return dir / IMAGE_XBE;
#else
    return FindXbe(dir);
#endif
}

}  // namespace

std::string Sha1(const std::vector<uint8_t>& data) {
    alignas(8) uint8_t ctx[128];
    uint8_t digest[20];
    crypto::ShaInit(ctx);
    crypto::ShaUpdate(ctx, data.data(), data.size());
    crypto::ShaFinal(ctx, digest);
    std::string hex;
    for (uint8_t b : digest) {
        hex += "0123456789abcdef"[b >> 4];
        hex += "0123456789abcdef"[b & 15];
    }
    return hex;
}

std::optional<StartFailure> FindGame(GameFiles& game) {
    if (const std::optional<fs::path>& given = GivenDisc()) {
        DiscCheck check = CheckDisc(*given);
        LOGR("Game: the given disc %s: %s", Utf8Path(*given).c_str(), check.why.c_str());
        if (check.state == DiscState::Ready) return OpenGame(check.path, game) ? std::nullopt : std::optional(StartFailure::NoDisc);
        ShowError("game", "The game cannot start from " + Utf8Path(*given) + "\n\n" + check.why);
        return check.state == DiscState::OtherRelease ? StartFailure::OtherRelease : StartFailure::NoDisc;
    }
    if (const std::string& chosen = Get().disc; !chosen.empty()) {
        DiscCheck check = CheckDisc(PathFromUtf8(chosen));
        LOGR("Game: the chosen disc %s: %s", chosen.c_str(), check.why.c_str());
        if (check.state == DiscState::Ready) return OpenGame(check.path, game) ? std::nullopt : std::optional(StartFailure::NoDisc);
    }
    fs::path assets = FindAssets();
    std::vector<fs::path> isos;
    std::error_code ec;
    if (!assets.empty())
        for (auto& e : fs::directory_iterator(assets, ec)) {
            std::wstring ext = e.path().extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
            if (HasDiscExtension(e.path()) && e.is_regular_file(ec)) isos.push_back(e.path());
        }
    std::sort(isos.begin(), isos.end());

    // the first copy with this xbe wins, the extracted files before any image; another release is kept to offer
    GameFiles other;
    std::unique_ptr<kernel::Disc> other_disc;
    fs::path other_name;
    auto consider = [&](const fs::path& name, std::vector<uint8_t> xbe, std::unique_ptr<kernel::Disc> disc) {
        std::string sha = Sha1(xbe);
        bool match = Runs(sha);
        LOGR("Game: %s in %s, sha1 %s%s", IMAGE_XBE, name.string().c_str(), sha.c_str(), match ? "" : ", another release");
        if (match) {
            game = {assets, std::move(xbe)};
            kernel::MountDisc(std::move(disc));
            return true;
        }
        if (other_name.empty() && !kStandIn) {
            other = {assets, std::move(xbe)};
            other_disc = std::move(disc);
            other_name = name;
        }
        return false;
    };

    std::vector<uint8_t> xbe;
#ifdef _WIN32
    if (!assets.empty() && ReadHostFile(assets / IMAGE_XBE, xbe) && consider(assets, std::move(xbe), nullptr)) return std::nullopt;
#else
    if (!assets.empty() && ReadHostFile(FindXbe(assets), xbe) && consider(assets, std::move(xbe), nullptr)) return std::nullopt;
#endif
    for (const fs::path& iso : isos) {
        auto disc = std::make_unique<kernel::Disc>();
        std::string error;
        if (!disc->Open(iso, error)) {
            LOGW("game: %s: %s", iso.string().c_str(), error.c_str());
            continue;
        }
        if (!disc->Load(IMAGE_XBE, xbe)) {
            LOGW("game: %s has no %s", iso.string().c_str(), IMAGE_XBE);
            continue;
        }
        if (consider(iso, std::move(xbe), std::move(disc))) return std::nullopt;
    }

    if (other_name.empty()) {
        ShowError("game", Utf8FromWide(kGame.missing));
        return StartFailure::NoDisc;
    }
    std::string name = Utf8Path(other_name.filename());
    if (!Ask(name + " is a different release of the game than this build was made from, and will most likely crash.\n\nStart it anyway?",
             Unattended::WaitsForAPerson)) {
        LOGE("game: %s is a different release, not started", name.c_str());
        return StartFailure::OtherRelease;
    }
    game = std::move(other);
    kernel::MountDisc(std::move(other_disc));
    return std::nullopt;
}

bool HasXbe(const fs::path& dir) {
    std::error_code ec;
    fs::path xbe = XbeIn(dir);
    return !xbe.empty() && fs::is_regular_file(xbe, ec);
}

DiscCheck CheckDisc(const fs::path& path) {
    DiscCheck check;
    check.path = path;
    std::error_code ec;
    std::vector<uint8_t> xbe;
    if (path.empty() || !fs::exists(path, ec)) {
        check.why = "It is not there any more.";
        return check;
    }
    if (fs::is_directory(path, ec)) {
        if (!ReadHostFile(XbeIn(path), xbe)) {
            check.state = DiscState::NoXbe;
            check.why = std::string("This folder has no ") + IMAGE_XBE + ".";
            return check;
        }
    } else {
        check.image = true;
        kernel::Disc disc;
        std::string error;
        if (!disc.Open(path, error)) {
            check.state = DiscState::NotADisc;
            check.why = "This file is no Xbox disc image.";
            LOGI("game: %s: %s", Utf8Path(path).c_str(), error.c_str());
            return check;
        }
        if (!disc.Load(IMAGE_XBE, xbe)) {
            check.state = DiscState::NoXbe;
            check.why = std::string("This disc image has no ") + IMAGE_XBE + ".";
            return check;
        }
    }
    check.sha1 = Sha1(xbe);
    check.title = TitleOf(xbe);
    if (Runs(check.sha1)) {
        check.state = DiscState::Ready;
        check.why = "Ready to play.";
    } else if (kStandIn) {
        check.state = DiscState::NoXbe;
        check.why = "This build was made from a stand-in and plays no game.";
    } else {
        check.state = DiscState::OtherRelease;
        check.why = "Another release of the game than this build was made from. It will most likely crash.";
    }
    return check;
}

std::vector<DiscCheck> FindDiscs() {
    std::vector<fs::path> paths;
    auto add = [&](const fs::path& p) {
        if (!p.empty() && std::find(paths.begin(), paths.end(), p) == paths.end()) paths.push_back(p);
    };
    if (!Get().disc.empty()) add(PathFromUtf8(Get().disc));
    std::error_code ec;
    fs::path assets = FindAssets();
    for (const fs::path& dir : {assets, ExeDir()}) {
        if (dir.empty()) continue;
        if (HasXbe(dir)) add(dir);
        std::vector<fs::path> images;
        fs::directory_iterator it(dir, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec))
            if (HasDiscExtension(it->path()) && it->is_regular_file(ec)) images.push_back(it->path());
        ec.clear();
        std::sort(images.begin(), images.end());
        for (const fs::path& image : images) add(image);
    }
    std::vector<DiscCheck> found;
    for (const fs::path& p : paths) found.push_back(CheckDisc(p));
    return found;
}

bool OpenGame(const fs::path& path, GameFiles& game) {
    std::error_code ec;
    std::vector<uint8_t> xbe;
    if (fs::is_directory(path, ec)) {
        if (!ReadHostFile(XbeIn(path), xbe)) return false;
        LOGR("Game: %s in %s, sha1 %s", IMAGE_XBE, Utf8Path(path).c_str(), Sha1(xbe).c_str());
        game = {path, std::move(xbe)};
        kernel::MountDisc(nullptr);
        return true;
    }
    auto disc = std::make_unique<kernel::Disc>();
    std::string error;
    if (!disc->Open(path, error) || !disc->Load(IMAGE_XBE, xbe)) {
        LOGE("game: %s: %s", Utf8Path(path).c_str(), error.empty() ? "no xbe" : error.c_str());
        return false;
    }
    LOGR("Game: %s in %s, sha1 %s", IMAGE_XBE, Utf8Path(path).c_str(), Sha1(xbe).c_str());
    game = {path.parent_path(), std::move(xbe)};
    kernel::MountDisc(std::move(disc));
    return true;
}

struct DiscFiles::Image {
    kernel::Disc disc;
};

DiscFiles::DiscFiles(const fs::path& path) : path_(path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) return;
    image_ = new Image;
    std::string error;
    if (!image_->disc.Open(path, error)) {
        delete image_;
        image_ = nullptr;
    }
}

DiscFiles::~DiscFiles() { delete image_; }

bool DiscFiles::Read(std::string_view path, std::vector<uint8_t>& out) const {
    std::string name(path);
    std::replace(name.begin(), name.end(), '/', '\\');
    if (image_) return image_->disc.Load(name, out);
    std::error_code ec;
    if (!fs::is_directory(path_, ec)) return false;
    fs::path at = path_;
    for (size_t from = 0; from <= name.size();) {
        size_t to = name.find('\\', from);
        if (to == std::string::npos) to = name.size();
        std::string part = name.substr(from, to - from);
        from = to + 1;
        if (part.empty()) continue;
        fs::path next = at / PathFromUtf8(part);
#ifndef _WIN32
        if (!fs::exists(next, ec))
            for (auto& e : fs::directory_iterator(at, ec)) {
                std::string have = e.path().filename().string();
                if (std::equal(have.begin(), have.end(), part.begin(), part.end(), [](char x, char y) {
                        return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y));
                    }))
                    next = e.path();
            }
#endif
        at = next;
    }
    return ReadHostFile(at, out);
}

}  // namespace app
