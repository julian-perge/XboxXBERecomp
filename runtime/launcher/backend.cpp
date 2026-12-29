#include "launcher/launcher.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "core/log.h"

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

}  // namespace launcher
