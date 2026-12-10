#include "ui/gpu_panorama.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "butil/log.hpp"

namespace biv {

namespace {

constexpr float kPI                  = 3.14159265358979323846f;
constexpr float kDEG_TO_RAD          = kPI / 180.0f;
constexpr float kPANO_PITCH_LIMIT    = 85.0f * kDEG_TO_RAD;
constexpr float kGLOBE_PITCH_LIMIT   = 89.0f * kDEG_TO_RAD;
constexpr float kPANO_BASE_FOV_DEG   = 75.0f;
constexpr float kPANO_MIN_FOV_DEG    = 25.0f;
constexpr float kPANO_MAX_FOV_DEG    = 115.0f;
constexpr float kGLOBE_FOV_DEG       = 45.0f;
constexpr float kGLOBE_BASE_DIST     = 2.8f;
constexpr float kGLOBE_MIN_DIST      = 1.35f;
constexpr float kGLOBE_MAX_DIST      = 6.0f;

constexpr double kSQUARE_ASPECT_MIN  = 0.92;
constexpr double kSQUARE_ASPECT_MAX  = 1.08;
constexpr double kWIDE_ASPECT_MIN    = 1.90;

constexpr const char* kPANORAMA_BODY = R"(
uniform sampler2D u_src;
uniform vec2 u_out_size;
uniform float u_img_aspect;
uniform int u_mode;
uniform float u_yaw;
uniform float u_pitch;
uniform float u_tan_half_fov;
uniform float u_cam_dist;

const float kPI = 3.14159265359;
const float kTWO_PI = 6.28318530718;
const float kHALF_PI = 1.57079632679;
const float kMERCATOR_MAX_LAT = 1.48442222975;
const vec3 kGLOBE_GRAY = vec3(0.502, 0.502, 0.502);

vec3 rotate_interior(vec3 d, float yaw, float pitch) {
    float cp = cos(pitch);
    float sp = sin(pitch);
    vec3 p = vec3(d.x, d.y * cp - d.z * sp, d.y * sp + d.z * cp);
    float cy = cos(yaw);
    float sy = sin(yaw);
    return vec3(p.x * cy - p.z * sy, p.y, p.x * sy + p.z * cy);
}

vec3 rotate_globe(vec3 p, float yaw, float pitch) {
    float cp = cos(pitch);
    float sp = sin(pitch);
    vec3 r = vec3(p.x, p.y * cp + p.z * sp, -p.y * sp + p.z * cp);
    float cy = cos(-yaw);
    float sy = sin(-yaw);
    return vec3(r.x * cy + r.z * sy, r.y, -r.x * sy + r.z * cy);
}

void main() {
    vec2 uv = gl_FragCoord.xy / max(u_out_size, vec2(1.0));
    float aspect = u_out_size.x / max(u_out_size.y, 1.0);
    float ndc_x = (uv.x * 2.0 - 1.0) * aspect;
    float ndc_y = 1.0 - uv.y * 2.0;

    vec3 ray = normalize(vec3(ndc_x * u_tan_half_fov, ndc_y * u_tan_half_fov, -1.0));

    if (u_mode == 1) {
        vec3 d = rotate_interior(ray, u_yaw, u_pitch);
        float lon = atan(d.x, -d.z);
        float lat = asin(clamp(d.y, -1.0, 1.0));
        vec2 tc = vec2(fract(lon / kTWO_PI + 0.5), clamp(0.5 - lat / kPI, 0.0, 1.0));
        gl_FragColor = texture2D(u_src, tc);
        return;
    }

    if (u_mode == 2) {
        vec3 d = rotate_interior(ray, u_yaw, u_pitch);
        float lon = atan(d.x, -d.z);
        float horiz = max(length(d.xz), 1e-5);
        float cyl_h = kTWO_PI / max(u_img_aspect, 0.001);
        float v = 0.5 - (d.y / horiz) / cyl_h;
        if (v < 0.0 || v > 1.0) {
            gl_FragColor = vec4(0.0);
            return;
        }
        vec2 tc = vec2(fract(lon / kTWO_PI + 0.5), v);
        gl_FragColor = texture2D(u_src, tc);
        return;
    }

    if (u_mode == 3) {
        vec3 d = rotate_interior(ray, u_yaw, u_pitch);
        float theta = acos(clamp(-d.z, -1.0, 1.0));
        float r = theta / kPI;
        float len_xy = length(d.xy);
        vec2 dir_xy = len_xy > 1e-5 ? (d.xy / len_xy) : vec2(0.0);
        vec2 tc = vec2(0.5 + 0.5 * r * dir_xy.x, 0.5 - 0.5 * r * dir_xy.y);
        if (length(tc - vec2(0.5)) > 0.5) {
            gl_FragColor = vec4(0.0);
            return;
        }
        gl_FragColor = texture2D(u_src, clamp(tc, 0.0, 1.0));
        return;
    }

    vec3 ro = vec3(0.0, 0.0, u_cam_dist);
    float b = dot(ro, ray);
    float c = dot(ro, ro) - 1.0;
    float disc = b * b - c;
    if (disc < 0.0) {
        gl_FragColor = vec4(0.0);
        return;
    }

    float sd = sqrt(disc);
    float t = -b - sd;
    vec3 hit = normalize(ro + ray * t);
    vec3 q = rotate_globe(hit, u_yaw, u_pitch);

    float lon = atan(q.x, q.z);
    float lat = asin(clamp(q.y, -1.0, 1.0));
    float u = fract(lon / kTWO_PI + 0.5);
    float edge_aa = smoothstep(0.0, 0.035, sd);

    vec3 color = kGLOBE_GRAY;
    if (u_mode == 4) {
        float v = clamp(0.5 - lat / kPI, 0.0, 1.0);
        vec4 tex = texture2D(u_src, vec2(u, v));
        color = mix(kGLOBE_GRAY, tex.rgb, tex.a);
    } else if (u_mode == 5) {
        if (abs(lat) <= kMERCATOR_MAX_LAT) {
            float merc_y = log(tan(0.25 * kPI + 0.5 * lat));
            float v = clamp(0.5 - merc_y / kTWO_PI, 0.0, 1.0);
            vec4 tex = texture2D(u_src, vec2(u, v));
            color = mix(kGLOBE_GRAY, tex.rgb, tex.a);
        }
    }

    gl_FragColor = vec4(color, edge_aa);
}
)";

}  // namespace

bool is_globe_projection(PanoramaProjection mode) noexcept {
    return mode == PanoramaProjection::GlobeEquirectangular || mode == PanoramaProjection::GlobeWebMercator;
}

bool is_panorama_compatible_aspect(int width, int height) noexcept {
    if (width <= 0 || height <= 0)
        return false;
    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    return (aspect >= kSQUARE_ASPECT_MIN && aspect <= kSQUARE_ASPECT_MAX) || aspect >= kWIDE_ASPECT_MIN;
}

void clamp_panorama_camera(PanoramaCamera& cam) noexcept {
    if (cam.mode == PanoramaProjection::None)
        return;
    const float pitch_limit = is_globe_projection(cam.mode) ? kGLOBE_PITCH_LIMIT : kPANO_PITCH_LIMIT;
    cam.pitch               = std::clamp(cam.pitch, -pitch_limit, pitch_limit);
    while (cam.yaw > kPI)
        cam.yaw -= 2.0f * kPI;
    while (cam.yaw < -kPI)
        cam.yaw += 2.0f * kPI;

    if (is_globe_projection(cam.mode)) {
        const float min_zoom = kGLOBE_BASE_DIST / kGLOBE_MAX_DIST;
        const float max_zoom = kGLOBE_BASE_DIST / kGLOBE_MIN_DIST;
        cam.zoom             = std::clamp(cam.zoom, min_zoom, max_zoom);
    } else {
        const float min_zoom = kPANO_BASE_FOV_DEG / kPANO_MAX_FOV_DEG;
        const float max_zoom = kPANO_BASE_FOV_DEG / kPANO_MIN_FOV_DEG;
        cam.zoom             = std::clamp(cam.zoom, min_zoom, max_zoom);
    }
}

GpuPanorama::~GpuPanorama() {
    teardown();
}

bool GpuPanorama::setup(const Env& env) {
    teardown();
    m_gl  = env.gl;
    m_fbo = env.fbo;
    m_vbo = env.vbo;
    if (!m_gl || !m_fbo || !m_vbo)
        return false;

    const std::string fs = std::string(gl::kFRAGMENT_PRELUDE) + kPANORAMA_BODY;
    const std::vector<const char*> uniforms = {
        "u_src", "u_out_size", "u_img_aspect", "u_mode", "u_yaw", "u_pitch", "u_tan_half_fov", "u_cam_dist"};
    if (!gl::compile_program(*m_gl, gl::kQUAD_VERTEX_SOURCE, fs, uniforms, m_prog, m_attrib))
        return false;
    if (env.expected_attrib >= 0 && m_attrib != env.expected_attrib) {
        butil::log.warn("panorama shader attribute location mismatch");
        teardown();
        return false;
    }
    m_ready = true;
    return true;
}

void GpuPanorama::teardown() {
    if (m_gl && m_prog.id)
        m_gl->DeleteProgram(m_prog.id);
    m_prog  = {};
    m_ready = false;
    m_gl    = nullptr;
}

bool GpuPanorama::render(gl::GLuint src, int src_w, int src_h, const PanoramaCamera& raw_cam,
    int out_w, int out_h, gl::GLuint target) {
    if (!m_ready || !src || !target || src_w <= 0 || src_h <= 0 || out_w <= 0 || out_h <= 0)
        return false;
    if (raw_cam.mode == PanoramaProjection::None)
        return false;

    PanoramaCamera cam = raw_cam;
    clamp_panorama_camera(cam);

    m_gl->BindFramebuffer(gl::kFRAMEBUFFER, m_fbo);
    m_gl->FramebufferTexture2D(gl::kFRAMEBUFFER, gl::kCOLOR_ATTACHMENT0, gl::kTEXTURE_2D, target, 0);
    if (m_gl->CheckFramebufferStatus(gl::kFRAMEBUFFER) != gl::kFRAMEBUFFER_COMPLETE)
        return false;

    m_gl->Viewport(0, 0, out_w, out_h);
    m_gl->UseProgram(m_prog.id);

    m_gl->ActiveTexture(gl::kTEXTURE0);
    m_gl->BindTexture(gl::kTEXTURE_2D, src);
    m_gl->TexParameteri(gl::kTEXTURE_2D, gl::kTEXTURE_MIN_FILTER, gl::kLINEAR);
    m_gl->TexParameteri(gl::kTEXTURE_2D, gl::kTEXTURE_MAG_FILTER, gl::kLINEAR);

    const bool globe = is_globe_projection(cam.mode);
    const float fov_deg = globe
        ? kGLOBE_FOV_DEG
        : std::clamp(kPANO_BASE_FOV_DEG / std::max(cam.zoom, 0.01f), kPANO_MIN_FOV_DEG, kPANO_MAX_FOV_DEG);
    const float tan_half_fov = std::tan(0.5f * fov_deg * kDEG_TO_RAD);
    const float cam_dist     = globe
        ? std::clamp(kGLOBE_BASE_DIST / std::max(cam.zoom, 0.01f), kGLOBE_MIN_DIST, kGLOBE_MAX_DIST)
        : 0.0f;

    m_gl->Uniform1i(m_prog.at("u_src"), 0);
    m_gl->Uniform2f(m_prog.at("u_out_size"), static_cast<float>(out_w), static_cast<float>(out_h));
    m_gl->Uniform1f(m_prog.at("u_img_aspect"), static_cast<float>(src_w) / static_cast<float>(src_h));
    m_gl->Uniform1i(m_prog.at("u_mode"), static_cast<int>(cam.mode));
    m_gl->Uniform1f(m_prog.at("u_yaw"), cam.yaw);
    m_gl->Uniform1f(m_prog.at("u_pitch"), cam.pitch);
    m_gl->Uniform1f(m_prog.at("u_tan_half_fov"), tan_half_fov);
    m_gl->Uniform1f(m_prog.at("u_cam_dist"), cam_dist);

    m_gl->BindBuffer(gl::kARRAY_BUFFER, m_vbo);
    m_gl->EnableVertexAttribArray(static_cast<gl::GLuint>(m_attrib));
    m_gl->VertexAttribPointer(static_cast<gl::GLuint>(m_attrib), 2, gl::kFLOAT, gl::kFALSE, 0, nullptr);
    m_gl->DrawArrays(gl::kTRIANGLE_STRIP, 0, 4);
    return true;
}

}  // namespace biv
