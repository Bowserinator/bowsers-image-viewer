#pragma once

#include "ui/gl_api.hpp"
#include "ui/gl_program.hpp"

namespace biv {

enum class PanoramaProjection {
    None = 0,
    Equirectangular = 1,
    Cylindrical = 2,
    Spherical = 3,
    GlobeEquirectangular = 4,
    GlobeWebMercator = 5,
};

struct PanoramaCamera {
    PanoramaProjection mode = PanoramaProjection::None;
    float yaw               = 0.0f;
    float pitch             = 0.0f;
    float zoom              = 1.0f;

    bool operator==(const PanoramaCamera&) const = default;
};

// True when the projection renders an exterior globe rather than an interior view.
[[nodiscard]] bool is_globe_projection(PanoramaProjection mode) noexcept;

// True when the image aspect ratio matches supported panorama or globe projections.
[[nodiscard]] bool is_panorama_compatible_aspect(int width, int height) noexcept;

// Clamps camera angles and zoom to valid bounds for the active projection.
void clamp_panorama_camera(PanoramaCamera& cam) noexcept;

// Unlit OpenGL raycast renderer for panorama and globe projections.
class GpuPanorama {
public:
    struct Env {
        gl::Api* gl               = nullptr;
        gl::GLuint fbo            = 0;
        gl::GLuint vbo            = 0;
        gl::GLint expected_attrib = -1;
    };

    GpuPanorama() = default;
    ~GpuPanorama();

    GpuPanorama(const GpuPanorama&)            = delete;
    GpuPanorama& operator=(const GpuPanorama&) = delete;

    [[nodiscard]] bool setup(const Env& env);
    void teardown();

    [[nodiscard]] bool render(gl::GLuint src, int src_w, int src_h, const PanoramaCamera& cam,
        int out_w, int out_h, gl::GLuint target);

private:
    gl::Api* m_gl      = nullptr;
    gl::GLuint m_fbo   = 0;
    gl::GLuint m_vbo   = 0;
    gl::Program m_prog;
    gl::GLint m_attrib = -1;
    bool m_ready       = false;
};

}  // namespace biv
