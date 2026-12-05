#pragma once

#include <memory>

#include "processing/histogram.hpp"
#include "ui/gl_api.hpp"

namespace biv {

// The histogram and vectorscope of an RGBA8 texture, computed on the GPU.
// Images with more than a few million pixels are sampled on an even grid.
// Needs a current GL context, and every call must come from the thread that
// owns it.
class GpuScopes {
public:
    struct Env {
        gl::Api* gl    = nullptr;
        gl::GLuint fbo = 0;  // scratch framebuffer the scopes may bind
        gl::GLuint vbo = 0;  // full-target quad as a triangle strip
    };

    GpuScopes();
    ~GpuScopes();
    GpuScopes(const GpuScopes&)            = delete;
    GpuScopes& operator=(const GpuScopes&) = delete;

    // Compiles the shaders and checks the context can run them. False if not.
    [[nodiscard]] bool setup(const Env& env);
    void teardown();

    // Counts the pixels at each value of the `w` x `h` texture `src`, which
    // is sampled without interpolation.
    [[nodiscard]] bool histogram(gl::GLuint src, int w, int h, channel::HistogramCounts& out);

    // Draws the vectorscope of `src` into `target`, an RGBA8 texture of
    // channel::kVECTORSCOPE_SIZE squared.
    [[nodiscard]] bool vectorscope(gl::GLuint src, int w, int h, gl::GLuint target);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace biv
