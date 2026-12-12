#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/gl_api.hpp"

namespace biv::gl {

// Pass-through vertex shader for full-target quads (attribute `a_pos`, -1..1).
inline constexpr const char* kQUAD_VERTEX_SOURCE = R"(#version 100
attribute vec2 a_pos;
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)";

// Start of every fragment shader: version and default float precision.
inline constexpr const char* kFRAGMENT_PRELUDE = R"(#version 100
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
)";

struct Program {
    GLuint id = 0;
    std::vector<std::pair<std::string, GLint>> uniforms;

    [[nodiscard]] GLint at(std::string_view name) const {
        for (const auto& [n, loc] : uniforms)
            if (n == name)
                return loc;
        return -1;
    }
};

// Uniform setters that do nothing when the uniform is absent from the program.
inline void set_int(Api& gl, const Program& p, std::string_view name, GLint v) {
    if (const GLint loc = p.at(name); loc >= 0)
        gl.Uniform1i(loc, v);
}

inline void set_float(Api& gl, const Program& p, std::string_view name, GLfloat v) {
    if (const GLint loc = p.at(name); loc >= 0)
        gl.Uniform1f(loc, v);
}

inline void set_vec2(Api& gl, const Program& p, std::string_view name, GLfloat x, GLfloat y) {
    if (const GLint loc = p.at(name); loc >= 0)
        gl.Uniform2f(loc, x, y);
}

inline void set_vec4(Api& gl, const Program& p, std::string_view name, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    if (const GLint loc = p.at(name); loc >= 0)
        gl.Uniform4f(loc, x, y, z, w);
}

// Builds and links a program, looking up the listed uniforms and the `a_pos`
// attribute. Uniforms the compiler dropped keep a location of -1. Logs and
// returns false on any failure.
[[nodiscard]] bool compile_program(Api& gl, const std::string& vertex, const std::string& fragment,
    const std::vector<const char*>& uniform_names, Program& out, GLint& attrib);

}  // namespace biv::gl
