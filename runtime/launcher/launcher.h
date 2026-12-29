#pragma once
#include <SDL3/SDL.h>

#include <RmlUi/Core.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "RmlUi_Platform_SDL.h"
#include "app/app.h"
#include "launcher/embedded.h"

namespace launcher {

std::filesystem::path OverrideDir();
bool ReadFile(const std::string& name, std::vector<uint8_t>& out);
std::vector<std::string> FontFiles();

class Renderer : public Rml::RenderInterface {
public:
    explicit Renderer(SDL_Renderer* renderer);
    void BeginFrame();

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override;
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;
    void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) override;
    Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override;
    void ReleaseTexture(Rml::TextureHandle texture) override;
    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;

    std::function<bool(const std::string& name, app::Picture& out)> pictures;

private:
    struct Geometry {
        std::vector<Rml::Vertex> vertices;
        std::vector<int> indices;
    };
    SDL_Renderer* renderer_;
    SDL_BlendMode blend_;
    SDL_Rect scissor_{};
    bool scissor_on_ = false;
    std::vector<SDL_Vertex> scratch_;
};

class Files : public Rml::FileInterface {
public:
    Rml::FileHandle Open(const Rml::String& path) override;
    void Close(Rml::FileHandle file) override;
    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
    bool Seek(Rml::FileHandle file, long offset, int origin) override;
    size_t Tell(Rml::FileHandle file) override;
    size_t Length(Rml::FileHandle file) override;
};

class System : public SystemInterface_SDL {
public:
    explicit System(SDL_Window* window) : SystemInterface_SDL(window) {}
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override;
};

bool DecodeImage(const std::vector<uint8_t>& file, app::Picture& out);
bool DecodeTitleImage(const std::vector<uint8_t>& xbe, app::Picture& out);
bool SavePng(const std::filesystem::path& path, const app::Picture& picture);

}  // namespace launcher
