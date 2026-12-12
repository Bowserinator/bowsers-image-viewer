#pragma once

#include <cstddef>
#include <cstdint>

// The few OpenGL (ES) entry points the image renderer needs, resolved at run
// time from whichever context is current so no GL headers or link-time GL
// library are required.

#ifdef _WIN32
#    define BIV_GLAPI __stdcall
#else
#    define BIV_GLAPI
#endif

namespace biv::gl {

using GLenum    = unsigned int;
using GLuint    = unsigned int;
using GLint     = int;
using GLsizei   = int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLubyte   = unsigned char;
using GLchar    = char;
using GLfloat   = float;
using GLsizeiptr = std::ptrdiff_t;

inline constexpr GLenum kFALSE                    = 0;
inline constexpr GLenum kTRUE                     = 1;
inline constexpr GLenum kPOINTS                   = 0x0000;
inline constexpr GLenum kZERO                     = 0;
inline constexpr GLenum kONE                      = 1;
inline constexpr GLenum kTRIANGLE_STRIP           = 0x0005;
inline constexpr GLenum kCULL_FACE                = 0x0B44;
inline constexpr GLenum kDEPTH_TEST               = 0x0B71;
inline constexpr GLenum kSTENCIL_TEST             = 0x0B90;
inline constexpr GLenum kVIEWPORT                 = 0x0BA2;
inline constexpr GLenum kSCISSOR_TEST             = 0x0C11;
inline constexpr GLenum kCOLOR_WRITEMASK          = 0x0C23;
inline constexpr GLenum kBLEND                    = 0x0BE2;
inline constexpr GLenum kTEXTURE_2D               = 0x0DE1;
inline constexpr GLenum kTEXTURE_BINDING_2D       = 0x8069;
inline constexpr GLenum kMAX_TEXTURE_SIZE         = 0x0D33;
inline constexpr GLenum kUNPACK_ALIGNMENT         = 0x0CF5;
inline constexpr GLenum kPACK_ALIGNMENT           = 0x0D05;
inline constexpr GLenum kUNSIGNED_BYTE            = 0x1401;
inline constexpr GLenum kFLOAT                    = 0x1406;
inline constexpr GLenum kHALF_FLOAT               = 0x140B;
inline constexpr GLenum kRGBA                     = 0x1908;
inline constexpr GLenum kRGBA16F                  = 0x881A;
inline constexpr GLenum kRGBA32F                  = 0x8814;
inline constexpr GLenum kBLEND_DST_RGB            = 0x80C8;
inline constexpr GLenum kBLEND_SRC_RGB            = 0x80C9;
inline constexpr GLenum kBLEND_DST_ALPHA          = 0x80CA;
inline constexpr GLenum kBLEND_SRC_ALPHA          = 0x80CB;
inline constexpr GLenum kMAX_VERTEX_TEXTURE_IMAGE_UNITS = 0x8B4C;
inline constexpr GLenum kNEAREST                  = 0x2600;
inline constexpr GLenum kLINEAR                   = 0x2601;
inline constexpr GLenum kTEXTURE_MAG_FILTER       = 0x2800;
inline constexpr GLenum kTEXTURE_MIN_FILTER       = 0x2801;
inline constexpr GLenum kTEXTURE_WRAP_S           = 0x2802;
inline constexpr GLenum kTEXTURE_WRAP_T           = 0x2803;
inline constexpr GLenum kCLAMP_TO_EDGE            = 0x812F;
inline constexpr GLenum kTEXTURE0                 = 0x84C0;
inline constexpr GLenum kACTIVE_TEXTURE           = 0x84E0;
inline constexpr GLenum kARRAY_BUFFER             = 0x8892;
inline constexpr GLenum kARRAY_BUFFER_BINDING     = 0x8894;
inline constexpr GLenum kSTATIC_DRAW              = 0x88E4;
inline constexpr GLenum kFRAGMENT_SHADER          = 0x8B30;
inline constexpr GLenum kVERTEX_SHADER            = 0x8B31;
inline constexpr GLenum kCOMPILE_STATUS           = 0x8B81;
inline constexpr GLenum kLINK_STATUS              = 0x8B82;
inline constexpr GLenum kINFO_LOG_LENGTH          = 0x8B84;
inline constexpr GLenum kCURRENT_PROGRAM          = 0x8B8D;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_ENABLED = 0x8622;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_SIZE = 0x8623;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_STRIDE = 0x8624;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_TYPE = 0x8625;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_POINTER = 0x8645;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_NORMALIZED = 0x886A;
inline constexpr GLenum kVERTEX_ATTRIB_ARRAY_BUFFER_BINDING = 0x889F;
inline constexpr GLenum kFRAMEBUFFER              = 0x8D40;
inline constexpr GLenum kFRAMEBUFFER_BINDING      = 0x8CA6;
inline constexpr GLenum kCOLOR_ATTACHMENT0        = 0x8CE0;
inline constexpr GLenum kFRAMEBUFFER_COMPLETE     = 0x8CD5;
inline constexpr GLenum kVERTEX_ARRAY_BINDING     = 0x85B5;
inline constexpr GLenum kVERSION                  = 0x1F02;
inline constexpr GLenum kNO_ERROR                 = 0;

// X(name, return type, parameter list)
#define BIV_GL_FUNCTIONS(X)                                                                                    \
    X(GetString, const GLubyte*, (GLenum))                                                                     \
    X(GetError, GLenum, ())                                                                                    \
    X(GetIntegerv, void, (GLenum, GLint*))                                                                     \
    X(GetBooleanv, void, (GLenum, GLboolean*))                                                                 \
    X(IsEnabled, GLboolean, (GLenum))                                                                          \
    X(Enable, void, (GLenum))                                                                                  \
    X(Disable, void, (GLenum))                                                                                 \
    X(ColorMask, void, (GLboolean, GLboolean, GLboolean, GLboolean))                                           \
    X(BlendFuncSeparate, void, (GLenum, GLenum, GLenum, GLenum))                                               \
    X(Viewport, void, (GLint, GLint, GLsizei, GLsizei))                                                        \
    X(DrawArrays, void, (GLenum, GLint, GLsizei))                                                              \
    X(ActiveTexture, void, (GLenum))                                                                           \
    X(GenTextures, void, (GLsizei, GLuint*))                                                                   \
    X(DeleteTextures, void, (GLsizei, const GLuint*))                                                          \
    X(BindTexture, void, (GLenum, GLuint))                                                                     \
    X(TexParameteri, void, (GLenum, GLenum, GLint))                                                            \
    X(TexImage2D, void, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))          \
    X(PixelStorei, void, (GLenum, GLint))                                                                      \
    X(ReadPixels, void, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))                               \
    X(CreateShader, GLuint, (GLenum))                                                                          \
    X(ShaderSource, void, (GLuint, GLsizei, const GLchar* const*, const GLint*))                               \
    X(CompileShader, void, (GLuint))                                                                           \
    X(GetShaderiv, void, (GLuint, GLenum, GLint*))                                                             \
    X(GetShaderInfoLog, void, (GLuint, GLsizei, GLsizei*, GLchar*))                                            \
    X(DeleteShader, void, (GLuint))                                                                            \
    X(CreateProgram, GLuint, ())                                                                               \
    X(AttachShader, void, (GLuint, GLuint))                                                                    \
    X(DetachShader, void, (GLuint, GLuint))                                                                    \
    X(LinkProgram, void, (GLuint))                                                                             \
    X(GetProgramiv, void, (GLuint, GLenum, GLint*))                                                            \
    X(GetProgramInfoLog, void, (GLuint, GLsizei, GLsizei*, GLchar*))                                           \
    X(DeleteProgram, void, (GLuint))                                                                           \
    X(UseProgram, void, (GLuint))                                                                              \
    X(GetUniformLocation, GLint, (GLuint, const GLchar*))                                                      \
    X(GetAttribLocation, GLint, (GLuint, const GLchar*))                                                       \
    X(Uniform1i, void, (GLint, GLint))                                                                         \
    X(Uniform1f, void, (GLint, GLfloat))                                                                       \
    X(Uniform2f, void, (GLint, GLfloat, GLfloat))                                                              \
    X(Uniform4f, void, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))                                            \
    X(GenBuffers, void, (GLsizei, GLuint*))                                                                    \
    X(DeleteBuffers, void, (GLsizei, const GLuint*))                                                           \
    X(BindBuffer, void, (GLenum, GLuint))                                                                      \
    X(BufferData, void, (GLenum, GLsizeiptr, const void*, GLenum))                                             \
    X(EnableVertexAttribArray, void, (GLuint))                                                                 \
    X(DisableVertexAttribArray, void, (GLuint))                                                                \
    X(GetVertexAttribiv, void, (GLuint, GLenum, GLint*))                                                       \
    X(GetVertexAttribPointerv, void, (GLuint, GLenum, void**))                                                 \
    X(VertexAttribPointer, void, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))                     \
    X(GenFramebuffers, void, (GLsizei, GLuint*))                                                               \
    X(DeleteFramebuffers, void, (GLsizei, const GLuint*))                                                      \
    X(BindFramebuffer, void, (GLenum, GLuint))                                                                 \
    X(FramebufferTexture2D, void, (GLenum, GLenum, GLenum, GLuint, GLint))                                     \
    X(CheckFramebufferStatus, GLenum, (GLenum))

// Vertex array objects do not exist in OpenGL ES 2.0, so they are resolved
// separately and only used where the context is new enough.
#define BIV_GL_VAO_FUNCTIONS(X)                                                                                \
    X(GenVertexArrays, void, (GLsizei, GLuint*))                                                               \
    X(DeleteVertexArrays, void, (GLsizei, const GLuint*))                                                      \
    X(BindVertexArray, void, (GLuint))

struct Api {
#define BIV_GL_DECLARE(name, ret, args) ret(BIV_GLAPI* name) args = nullptr;
    BIV_GL_FUNCTIONS(BIV_GL_DECLARE)
    BIV_GL_VAO_FUNCTIONS(BIV_GL_DECLARE)
#undef BIV_GL_DECLARE

    [[nodiscard]] bool has_vertex_arrays() const noexcept { return GenVertexArrays && BindVertexArray; }
};

// Resolves every entry point against the context that is current on this
// thread. Returns false (leaving `api` unusable) if a required one is missing.
[[nodiscard]] bool load(Api& api);

}  // namespace biv::gl
