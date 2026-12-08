// The few OpenGL calls the GUI makes itself, besides ImGui's renderer: RGBA textures for pictures (Game View, Map)
// and an off-screen target for --screenshot. Functions are fetched through SDL_GL_GetProcAddress, so nothing links
// against an OpenGL library.
#pragma once

#include <imgui.h>

#include <cstdint>
#include <vector>

namespace gl {

// Loads the functions; call once with the context current. False if any is missing.
bool load();
// Clears the bound framebuffer's [0, width) x [0, height) to a colour.
void clear(int width, int height, ImVec4 colour);

// An RGBA8 texture for ImGui::Image: ImGui::Image(tex.id(), size). upload() replaces the picture.
class Texture {
public:
    Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    ~Texture();

    // stride_bytes 0 = width * 4. Row 0 is the top of the picture.
    void upload(const uint8_t* rgba, int width, int height, int stride_bytes = 0);
    void reset();
    ImTextureID id() const { return ImTextureID(tex_); }
    int width() const { return w_; }
    int height() const { return h_; }
    explicit operator bool() const { return tex_ != 0; }

private:
    unsigned tex_ = 0;
    int w_ = 0, h_ = 0;
};

// An off-screen framebuffer the size of the window (--screenshot draws here: a hidden window's back buffer need not
// hold pixels).
class Target {
public:
    ~Target();
    bool create(int width, int height);
    void bind() const;
    // Reads the pixels top row first.
    bool read(std::vector<uint8_t>& rgba) const;
    int width() const { return w_; }
    int height() const { return h_; }

private:
    unsigned fbo_ = 0, tex_ = 0;
    int w_ = 0, h_ = 0;
};

}  // namespace gl
