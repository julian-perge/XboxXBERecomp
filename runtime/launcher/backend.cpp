#include "launcher/launcher.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "core/log.h"
#include "xbe/xbe.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>

namespace launcher {

namespace fs = std::filesystem;

fs::path OverrideDir() { return app::ExeDir() / "launcher"; }

namespace {

const EmbeddedFile* FindEmbedded(const std::string& name) {
    for (const char* prefix : {"game/", "sdk/"})
        for (size_t i = 0; i < kEmbeddedFileCount; i++)
            if (kEmbeddedFiles[i].name == prefix + name) return &kEmbeddedFiles[i];
    return nullptr;
}

bool FontName(const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return lower.ends_with(".ttf") || lower.ends_with(".otf");
}

struct OpenFile {
    std::vector<uint8_t> bytes;
    size_t at = 0;
};

}  // namespace

bool ReadFile(const std::string& name, std::vector<uint8_t>& out) {
    if (name.find("..") != std::string::npos) return false;
    std::error_code ec;
    fs::path local = OverrideDir() / app::PathFromUtf8(name);
    if (fs::is_regular_file(local, ec)) {
        std::ifstream f(local, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(f), {});
        return bool(f) || f.eof();
    }
    if (const EmbeddedFile* e = FindEmbedded(name)) {
        out.assign(e->data, e->data + e->size);
        return true;
    }
    return false;
}

std::vector<std::string> FontFiles() {
    std::vector<std::string> names;
    auto add = [&](std::string name) {
        if (FontName(name) && std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
    };
    std::error_code ec;
    fs::recursive_directory_iterator it(OverrideDir(), ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::u8string name = it->path().lexically_relative(OverrideDir()).generic_u8string();
        if (it->is_regular_file(ec)) add(std::string(name.begin(), name.end()));
    }
    for (size_t i = 0; i < kEmbeddedFileCount; i++) {
        std::string name = kEmbeddedFiles[i].name;
        add(name.substr(name.find('/') + 1));
    }
    return names;
}

Renderer::Renderer(SDL_Renderer* renderer) : renderer_(renderer) {
    blend_ = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                                        SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
}

void Renderer::BeginFrame() {
    SDL_SetRenderViewport(renderer_, nullptr);
    SDL_SetRenderClipRect(renderer_, nullptr);
    scissor_on_ = false;
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    SDL_SetRenderDrawBlendMode(renderer_, blend_);
}

Rml::CompiledGeometryHandle Renderer::CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) {
    auto* g = new Geometry{{vertices.begin(), vertices.end()}, {indices.begin(), indices.end()}};
    return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
}

void Renderer::ReleaseGeometry(Rml::CompiledGeometryHandle geometry) { delete reinterpret_cast<Geometry*>(geometry); }

void Renderer::RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) {
    const Geometry& g = *reinterpret_cast<const Geometry*>(handle);
    scratch_.resize(g.vertices.size());
    for (size_t i = 0; i < g.vertices.size(); i++) {
        const Rml::Vertex& v = g.vertices[i];
        SDL_Vertex& out = scratch_[i];
        out.position = {v.position.x + translation.x, v.position.y + translation.y};
        out.tex_coord = {v.tex_coord.x, v.tex_coord.y};
        out.color = {v.colour.red / 255.0f, v.colour.green / 255.0f, v.colour.blue / 255.0f, v.colour.alpha / 255.0f};
    }
    SDL_RenderGeometry(renderer_, reinterpret_cast<SDL_Texture*>(texture), scratch_.data(), int(scratch_.size()),
                       g.indices.data(), int(g.indices.size()));
}

Rml::TextureHandle Renderer::LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) {
    app::Picture picture;
    bool ok = false;
    if (source.rfind("disc:", 0) == 0) {
        ok = pictures && pictures(source.substr(5), picture);
        // RmlUi 6.3 never loads a source again after one failure, also not after Rml::ReleaseTextures
        // (FileTextureDatabase::EnsureLoaded, https://github.com/mikke89/RmlUi/blob/6.3/Source/Core/TextureDatabase.cpp).
        if (!ok || !picture.width || !picture.height) {
            picture.width = picture.height = 1;
            picture.rgba.assign(4, 0);
            ok = true;
        }
    } else {
        std::vector<uint8_t> bytes;
        ok = ReadFile(source, bytes) && DecodeImage(bytes, picture);
    }
    if (!ok || !picture.width || !picture.height) return {};
    for (size_t i = 0; i < picture.rgba.size(); i += 4) {
        uint32_t a = picture.rgba[i + 3];
        for (size_t c = 0; c < 3; c++) picture.rgba[i + c] = uint8_t(picture.rgba[i + c] * a / 255);
    }
    dimensions = {int(picture.width), int(picture.height)};
    return GenerateTexture({picture.rgba.data(), picture.rgba.size()}, dimensions);
}

Rml::TextureHandle Renderer::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) {
    SDL_Surface* surface = SDL_CreateSurfaceFrom(dimensions.x, dimensions.y, SDL_PIXELFORMAT_RGBA32,
                                                 const_cast<Rml::byte*>(source.data()), dimensions.x * 4);
    if (!surface) return {};
    SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer_, surface);
    SDL_DestroySurface(surface);
    if (!texture) return {};
    SDL_SetTextureBlendMode(texture, blend_);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
    return reinterpret_cast<Rml::TextureHandle>(texture);
}

void Renderer::ReleaseTexture(Rml::TextureHandle texture) { SDL_DestroyTexture(reinterpret_cast<SDL_Texture*>(texture)); }

void Renderer::EnableScissorRegion(bool enable) {
    scissor_on_ = enable;
    SDL_SetRenderClipRect(renderer_, enable ? &scissor_ : nullptr);
}

void Renderer::SetScissorRegion(Rml::Rectanglei region) {
    scissor_ = {region.Left(), region.Top(), region.Width(), region.Height()};
    if (scissor_on_) SDL_SetRenderClipRect(renderer_, &scissor_);
}

Rml::FileHandle Files::Open(const Rml::String& path) {
    auto file = std::make_unique<OpenFile>();
    if (!ReadFile(path, file->bytes)) return {};
    return reinterpret_cast<Rml::FileHandle>(file.release());
}

void Files::Close(Rml::FileHandle file) { delete reinterpret_cast<OpenFile*>(file); }

size_t Files::Read(void* buffer, size_t size, Rml::FileHandle file) {
    auto* f = reinterpret_cast<OpenFile*>(file);
    size_t n = std::min(size, f->bytes.size() - f->at);
    std::memcpy(buffer, f->bytes.data() + f->at, n);
    f->at += n;
    return n;
}

bool Files::Seek(Rml::FileHandle file, long offset, int origin) {
    auto* f = reinterpret_cast<OpenFile*>(file);
    long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? long(f->at) : long(f->bytes.size());
    long to = base + offset;
    if (to < 0 || size_t(to) > f->bytes.size()) return false;
    f->at = size_t(to);
    return true;
}

size_t Files::Tell(Rml::FileHandle file) { return reinterpret_cast<OpenFile*>(file)->at; }

size_t Files::Length(Rml::FileHandle file) { return reinterpret_cast<OpenFile*>(file)->bytes.size(); }

bool System::LogMessage(Rml::Log::Type type, const Rml::String& message) {
    if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT) LOGE("launcher: rmlui: %s", message.c_str());
    else if (type == Rml::Log::LT_WARNING) LOGR("launcher: rmlui: warning: %s", message.c_str());
    else LOGI("launcher: rmlui: %s", message.c_str());
    return true;
}

bool DecodeImage(const std::vector<uint8_t>& file, app::Picture& out) {
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &channels, 4);
    if (!pixels) return false;
    out.width = uint32_t(w);
    out.height = uint32_t(h);
    out.rgba.assign(pixels, pixels + size_t(w) * size_t(h) * 4);
    stbi_image_free(pixels);
    return true;
}

bool SavePng(const fs::path& path, const app::Picture& picture) {
    std::vector<uint8_t> png;
    auto put = [](void* context, void* data, int size) {
        auto* bytes = static_cast<std::vector<uint8_t>*>(context);
        bytes->insert(bytes->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    };
    if (!stbi_write_png_to_func(put, &png, int(picture.width), int(picture.height), 4, picture.rgba.data(),
                                int(picture.width * 4)))
        return false;
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    return bool(f);
}

namespace {

uint32_t Color565(uint16_t c) {
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return (r * 255 / 31) | (g * 255 / 63) << 8 | (b * 255 / 31) << 16;
}

void PutBlockColors(const uint8_t* block, bool dxt1, uint32_t* rgba, const uint8_t* alpha) {
    uint16_t c0 = uint16_t(block[0] | block[1] << 8), c1 = uint16_t(block[2] | block[3] << 8);
    uint32_t colors[4] = {Color565(c0), Color565(c1), 0, 0};
    auto mix = [&](int a, int b, int wa, int wb, int div) {
        uint32_t out = 0;
        for (int s = 0; s < 24; s += 8)
            out |= ((((colors[a] >> s) & 255) * uint32_t(wa) + ((colors[b] >> s) & 255) * uint32_t(wb)) / uint32_t(div)) << s;
        return out;
    };
    bool four = !dxt1 || c0 > c1;
    colors[2] = four ? mix(0, 1, 2, 1, 3) : mix(0, 1, 1, 1, 2);
    colors[3] = four ? mix(0, 1, 1, 2, 3) : 0;
    uint32_t bits = uint32_t(block[4] | block[5] << 8 | block[6] << 16 | uint32_t(block[7]) << 24);
    for (int i = 0; i < 16; i++) {
        uint32_t index = (bits >> (i * 2)) & 3;
        uint32_t a = alpha ? alpha[i] : (dxt1 && !four && index == 3 ? 0 : 255);
        rgba[i] = colors[index] | a << 24;
    }
}

void Dxt5Alpha(const uint8_t* block, uint8_t* alpha) {
    uint8_t a[8] = {block[0], block[1]};
    if (a[0] > a[1])
        for (int i = 1; i < 7; i++) a[i + 1] = uint8_t(((7 - i) * a[0] + i * a[1]) / 7);
    else {
        for (int i = 1; i < 5; i++) a[i + 1] = uint8_t(((5 - i) * a[0] + i * a[1]) / 5);
        a[6] = 0;
        a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= uint64_t(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) alpha[i] = a[(bits >> (3 * i)) & 7];
}

uint32_t Swizzled(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    uint32_t offset = 0, bit = 0;
    for (uint32_t mask = 1; mask < width || mask < height; mask <<= 1) {
        if (mask < width) offset |= ((x & mask) ? 1u : 0u) << bit++;
        if (mask < height) offset |= ((y & mask) ? 1u : 0u) << bit++;
    }
    return offset;
}

}  // namespace

bool DecodeTitleImage(const std::vector<uint8_t>& file, app::Picture& out) {
    xbe::Image image;
    std::string error;
    if (!image.Parse(file, error)) return false;
    const xbe::Section* section = nullptr;
    for (const xbe::Section& s : image.sections)
        if (s.name == "$$XTIMAGE") section = &s;
    if (!section || size_t(section->raw) + section->rsize > file.size() || section->rsize < 32) return false;
    const uint8_t* xpr = file.data() + section->raw;
    auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, xpr + at, 4);
        return v;
    };
    if (std::memcmp(xpr, "XPR0", 4) != 0) return false;
    uint32_t header = u32(8), data = u32(16), format = u32(24);
    uint32_t code = (format >> 8) & 0xFF;
    uint32_t width = 1u << ((format >> 20) & 15), height = 1u << ((format >> 24) & 15);
    if (width > 1024 || height > 1024) return false;
    size_t at = size_t(header) + data;
    size_t pixels = size_t(width) * height;
    out.width = width;
    out.height = height;
    out.rgba.assign(pixels * 4, 0);
    auto put = [&](uint32_t x, uint32_t y, uint32_t argb) {
        uint8_t* p = out.rgba.data() + (size_t(y) * width + x) * 4;
        p[0] = uint8_t(argb >> 16);
        p[1] = uint8_t(argb >> 8);
        p[2] = uint8_t(argb);
        p[3] = uint8_t(argb >> 24);
    };
    auto have = [&](size_t bytes) { return at + bytes <= section->rsize; };
    if (code == 0x0C || code == 0x0E || code == 0x0F) {
        size_t block_bytes = code == 0x0C ? 8 : 16;
        if (!have(size_t(std::max(width / 4, 1u)) * std::max(height / 4, 1u) * block_bytes)) return false;
        for (uint32_t by = 0; by < height; by += 4)
            for (uint32_t bx = 0; bx < width; bx += 4) {
                const uint8_t* block = xpr + at;
                at += block_bytes;
                uint8_t alpha[16];
                const uint8_t* use_alpha = nullptr;
                if (code == 0x0E) {
                    for (int i = 0; i < 16; i++) alpha[i] = uint8_t(((block[i / 2] >> ((i & 1) * 4)) & 15) * 17);
                    use_alpha = alpha;
                } else if (code == 0x0F) {
                    Dxt5Alpha(block, alpha);
                    use_alpha = alpha;
                }
                uint32_t texels[16];
                PutBlockColors(code == 0x0C ? block : block + 8, code == 0x0C, texels, use_alpha);
                for (int i = 0; i < 16; i++) {
                    uint32_t x = bx + uint32_t(i % 4), y = by + uint32_t(i / 4);
                    uint32_t abgr = texels[i];
                    uint32_t argb = (abgr & 0xFF00FF00) | (abgr & 0xFF) << 16 | (abgr >> 16 & 0xFF);
                    if (x < width && y < height) put(x, y, argb);
                }
            }
        return true;
    }
    bool swizzled = code == 0x06 || code == 0x07;
    bool linear = code == 0x12 || code == 0x1E;
    if (!(swizzled || linear) || !have(pixels * 4)) return false;
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++) {
            size_t index = swizzled ? Swizzled(x, y, width, height) : size_t(y) * width + x;
            uint32_t argb;
            std::memcpy(&argb, xpr + at + index * 4, 4);
            if (code == 0x07 || code == 0x1E) argb |= 0xFF000000;
            put(x, y, argb);
        }
    return true;
}

}  // namespace launcher
