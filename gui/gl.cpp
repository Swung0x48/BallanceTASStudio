#include "gl.hpp"

#include <SDL3/SDL.h>

#include <cstring>

namespace gl {
namespace {

#if defined(_WIN32)
#define BTS_GLAPI __stdcall
#else
#define BTS_GLAPI
#endif

using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLsizei = int;

constexpr GLenum TEXTURE_2D = 0x0DE1, RGBA = 0x1908, RGBA8 = 0x8058, UNSIGNED_BYTE = 0x1401,
                 TEXTURE_MIN_FILTER = 0x2801, TEXTURE_MAG_FILTER = 0x2800, LINEAR = 0x2601, TEXTURE_WRAP_S = 0x2802,
                 TEXTURE_WRAP_T = 0x2803, CLAMP_TO_EDGE = 0x812F, UNPACK_ROW_LENGTH = 0x0CF2,
                 UNPACK_ALIGNMENT = 0x0CF5, PACK_ALIGNMENT = 0x0D05, FRAMEBUFFER = 0x8D40,
                 COLOR_ATTACHMENT0 = 0x8CE0, FRAMEBUFFER_COMPLETE = 0x8CD5, COLOR_BUFFER_BIT = 0x4000;

struct Functions {
    void(BTS_GLAPI* GenTextures)(GLsizei, GLuint*);
    void(BTS_GLAPI* DeleteTextures)(GLsizei, const GLuint*);
    void(BTS_GLAPI* BindTexture)(GLenum, GLuint);
    void(BTS_GLAPI* TexParameteri)(GLenum, GLenum, GLint);
    void(BTS_GLAPI* TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    void(BTS_GLAPI* PixelStorei)(GLenum, GLint);
    void(BTS_GLAPI* ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
    void(BTS_GLAPI* GenFramebuffers)(GLsizei, GLuint*);
    void(BTS_GLAPI* DeleteFramebuffers)(GLsizei, const GLuint*);
    void(BTS_GLAPI* BindFramebuffer)(GLenum, GLuint);
    void(BTS_GLAPI* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum(BTS_GLAPI* CheckFramebufferStatus)(GLenum);
    void(BTS_GLAPI* Viewport)(GLint, GLint, GLsizei, GLsizei);
    void(BTS_GLAPI* ClearColor)(float, float, float, float);
    void(BTS_GLAPI* Clear)(unsigned);
} f;

template <class T>
bool get(T& fn, const char* name) {
    fn = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

}  // namespace

bool load() {
    return get(f.GenTextures, "glGenTextures") && get(f.DeleteTextures, "glDeleteTextures") &&
           get(f.BindTexture, "glBindTexture") && get(f.TexParameteri, "glTexParameteri") &&
           get(f.TexImage2D, "glTexImage2D") && get(f.PixelStorei, "glPixelStorei") &&
           get(f.ReadPixels, "glReadPixels") && get(f.GenFramebuffers, "glGenFramebuffers") &&
           get(f.DeleteFramebuffers, "glDeleteFramebuffers") && get(f.BindFramebuffer, "glBindFramebuffer") &&
           get(f.FramebufferTexture2D, "glFramebufferTexture2D") &&
           get(f.CheckFramebufferStatus, "glCheckFramebufferStatus") && get(f.Viewport, "glViewport") &&
           get(f.ClearColor, "glClearColor") && get(f.Clear, "glClear");
}

void clear(int width, int height, ImVec4 c) {
    f.Viewport(0, 0, width, height);
    f.ClearColor(c.x, c.y, c.z, c.w);
    f.Clear(COLOR_BUFFER_BIT);
}

// A texture or target still alive at exit (a window's static, main's target) may outlive the GL context: it is then
// left to the driver.
Texture::~Texture() {
    if (SDL_GL_GetCurrentContext()) reset();
}

void Texture::reset() {
    if (tex_) f.DeleteTextures(1, &tex_);
    tex_ = 0;
    w_ = h_ = 0;
}

void Texture::upload(const uint8_t* rgba, int width, int height, int stride_bytes) {
    if (!rgba || width <= 0 || height <= 0) return reset();
    if (!tex_) {
        f.GenTextures(1, &tex_);
        f.BindTexture(TEXTURE_2D, tex_);
        f.TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, LINEAR);
        f.TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, LINEAR);
        f.TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, CLAMP_TO_EDGE);
        f.TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, CLAMP_TO_EDGE);
    }
    f.BindTexture(TEXTURE_2D, tex_);
    f.PixelStorei(UNPACK_ALIGNMENT, 1);
    f.PixelStorei(UNPACK_ROW_LENGTH, stride_bytes > 0 ? stride_bytes / 4 : 0);
    f.TexImage2D(TEXTURE_2D, 0, GLint(RGBA8), width, height, 0, RGBA, UNSIGNED_BYTE, rgba);
    f.PixelStorei(UNPACK_ROW_LENGTH, 0);
    w_ = width;
    h_ = height;
}

Target::~Target() {
    if (!SDL_GL_GetCurrentContext()) return;
    if (fbo_) f.DeleteFramebuffers(1, &fbo_);
    if (tex_) f.DeleteTextures(1, &tex_);
}

bool Target::create(int width, int height) {
    f.GenTextures(1, &tex_);
    f.BindTexture(TEXTURE_2D, tex_);
    f.TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, LINEAR);
    f.TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, LINEAR);
    f.TexImage2D(TEXTURE_2D, 0, GLint(RGBA8), width, height, 0, RGBA, UNSIGNED_BYTE, nullptr);
    f.GenFramebuffers(1, &fbo_);
    f.BindFramebuffer(FRAMEBUFFER, fbo_);
    f.FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0, TEXTURE_2D, tex_, 0);
    bool ok = f.CheckFramebufferStatus(FRAMEBUFFER) == FRAMEBUFFER_COMPLETE;
    w_ = width;
    h_ = height;
    return ok;
}

void Target::bind() const { f.BindFramebuffer(FRAMEBUFFER, fbo_); }

bool Target::read(std::vector<uint8_t>& rgba) const {
    if (!fbo_) return false;
    std::vector<uint8_t> raw(size_t(w_) * size_t(h_) * 4);
    f.BindFramebuffer(FRAMEBUFFER, fbo_);
    f.PixelStorei(PACK_ALIGNMENT, 1);
    f.ReadPixels(0, 0, w_, h_, RGBA, UNSIGNED_BYTE, raw.data());
    // OpenGL's rows start at the bottom.
    size_t row = size_t(w_) * 4;
    rgba.resize(raw.size());
    for (int y = 0; y < h_; ++y) std::memcpy(&rgba[size_t(y) * row], &raw[size_t(h_ - 1 - y) * row], row);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return true;
}

}  // namespace gl
