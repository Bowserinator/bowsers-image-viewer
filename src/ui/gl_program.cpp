#include "ui/gl_program.hpp"

#include <algorithm>

#include "butil/log.hpp"

namespace biv::gl {

bool compile_program(Api& gl, const std::string& vs, const std::string& fs,
    const std::vector<const char*>& uniform_names, Program& out, GLint& attrib) {
    const auto build = [&](GLenum type, const std::string& text) -> GLuint {
        const GLuint shader = gl.CreateShader(type);
        const char* ptr     = text.c_str();
        gl.ShaderSource(shader, 1, &ptr, nullptr);
        gl.CompileShader(shader);
        GLint ok = 0;
        gl.GetShaderiv(shader, kCOMPILE_STATUS, &ok);
        if (!ok) {
            GLint len = 0;
            gl.GetShaderiv(shader, kINFO_LOG_LENGTH, &len);
            std::string log(static_cast<std::size_t>(std::max(len, 1)), '\0');
            gl.GetShaderInfoLog(shader, len, nullptr, log.data());
            butil::log.warn("GPU shader failed to compile: {}", log.c_str());
            gl.DeleteShader(shader);
            return 0;
        }
        return shader;
    };

    const GLuint v = build(kVERTEX_SHADER, vs);
    const GLuint f = build(kFRAGMENT_SHADER, fs);
    if (!v || !f) {
        if (v)
            gl.DeleteShader(v);
        if (f)
            gl.DeleteShader(f);
        return false;
    }
    const GLuint program = gl.CreateProgram();
    gl.AttachShader(program, v);
    gl.AttachShader(program, f);
    gl.LinkProgram(program);
    gl.DetachShader(program, v);
    gl.DetachShader(program, f);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    GLint linked = 0;
    gl.GetProgramiv(program, kLINK_STATUS, &linked);
    if (!linked) {
        GLint len = 0;
        gl.GetProgramiv(program, kINFO_LOG_LENGTH, &len);
        std::string log(static_cast<std::size_t>(std::max(len, 1)), '\0');
        gl.GetProgramInfoLog(program, len, nullptr, log.data());
        butil::log.warn("GPU shader failed to link: {}", log.c_str());
        gl.DeleteProgram(program);
        return false;
    }
    out.id = program;
    out.uniforms.clear();
    for (const char* name : uniform_names) {
        const GLint location = gl.GetUniformLocation(program, name);
        if (location < 0)
            butil::log.warn("GPU shader uniform {} not found (unused or optimized out)", name);
        out.uniforms.emplace_back(name, location);
    }
    attrib = gl.GetAttribLocation(program, "a_pos");
    if (attrib < 0)
        butil::log.warn("GPU shader attribute a_pos not found");
    return attrib >= 0;
}

}  // namespace biv::gl
