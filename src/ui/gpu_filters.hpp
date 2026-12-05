#pragma once

#include <memory>

#include "processing/channel_mode.hpp"
#include "ui/gl_api.hpp"

namespace biv {

// The analysis views (channel isolation, edges, superpixels, ...) and the
// heatmap overlay, computed on the GPU. Everything is drawn into a texture
// handed in by the caller; no pixels travel back to the CPU. Needs a current
// GL context, and every call must come from the thread that owns it.
class GpuFilters {
public:
    struct Env {
        gl::Api* gl           = nullptr;
        gl::GLuint fbo        = 0;  // scratch framebuffer the filters may bind
        gl::GLuint vbo        = 0;  // full-target quad as a triangle strip
        bool half_targets     = false;  // half-float render targets work
        gl::GLint expected_attrib = -1;
    };

    GpuFilters();
    ~GpuFilters();
    GpuFilters(const GpuFilters&)            = delete;
    GpuFilters& operator=(const GpuFilters&) = delete;

    // Compiles the shaders. False if the context can't run them.
    [[nodiscard]] bool setup(const Env& env);
    void teardown();

    // Vertex attribute location every filter program reads the quad from.
    [[nodiscard]] gl::GLint attrib() const;

    // Whether `mode` can run on this context.
    [[nodiscard]] bool supports(channel::Mode mode) const;

    // Draws `mode` (and, if asked, the heatmap) of the `w` x `h` RGBA8 texture
    // `src` into `target`, an RGBA8 texture of the same size. `src` is sampled
    // without interpolation; its filter parameters are set accordingly.
    [[nodiscard]] bool render(gl::GLuint src, int w, int h, channel::Mode mode, const channel::Params& params,
        bool heatmap, gl::GLuint target);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace biv
