#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "processing/edit_stack.hpp"
#include "ui/gl_api.hpp"

namespace biv {

// Evaluates non-destructive image edits on RGBA8 textures on the GPU.
// Needs a current GL context, and every call must come from its owning thread.
class GpuEdits {
public:
    struct Env {
        gl::Api* gl               = nullptr;
        gl::GLuint fbo            = 0;
        gl::GLuint vbo            = 0;
        gl::GLint expected_attrib = -1;
    };

    GpuEdits();
    ~GpuEdits();
    GpuEdits(const GpuEdits&)            = delete;
    GpuEdits& operator=(const GpuEdits&) = delete;

    [[nodiscard]] bool setup(const Env& env);
    void teardown();

    [[nodiscard]] gl::GLint attrib() const;

    [[nodiscard]] bool render_action(gl::GLuint src, int src_w, int src_h, const edit::EditAction& action,
        gl::GLuint target, int out_w, int out_h);

    [[nodiscard]] bool render_stack(gl::GLuint src, int src_w, int src_h,
        const std::vector<edit::EditAction>& actions, const std::optional<edit::EditAction>& preview,
        gl::GLuint target, int& out_w, int& out_h);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace biv
