#include "gl_api.hpp"

#include <string>

#ifdef _WIN32
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace biv::gl {

namespace {

using ProcLookup = void* (*)(const char*);

#ifdef _WIN32
using Module = HMODULE;

Module open_module(const char* name) {
    return LoadLibraryA(name);
}

void* symbol(Module m, const char* name) {
    return m ? reinterpret_cast<void*>(GetProcAddress(m, name)) : nullptr;
}

// wglGetProcAddress signals failure with a handful of small sentinel values.
bool is_valid(void* p) {
    const auto v = reinterpret_cast<std::intptr_t>(p);
    return p && v != 1 && v != 2 && v != 3 && v != -1;
}

constexpr const char* kEGL_LIBS[] = {"libEGL.dll"};
constexpr const char* kDESKTOP_GL_LIBS[] = {"opengl32.dll"};
#elif defined(__APPLE__)
using Module = void*;

Module open_module(const char* name) {
    return dlopen(name, RTLD_LAZY | RTLD_LOCAL);
}

void* symbol(Module m, const char* name) {
    return m ? dlsym(m, name) : nullptr;
}

bool is_valid(void* p) {
    return p != nullptr;
}

constexpr const char* kEGL_LIBS[]        = {nullptr};
constexpr const char* kDESKTOP_GL_LIBS[] = {"/System/Library/Frameworks/OpenGL.framework/OpenGL"};
#else
using Module = void*;

Module open_module(const char* name) {
    return dlopen(name, RTLD_LAZY | RTLD_LOCAL);
}

void* symbol(Module m, const char* name) {
    return m ? dlsym(m, name) : nullptr;
}

bool is_valid(void* p) {
    return p != nullptr;
}

constexpr const char* kEGL_LIBS[]        = {"libEGL.so.1", "libEGL.so"};
constexpr const char* kDESKTOP_GL_LIBS[] = {"libGL.so.1", "libGL.so"};
#endif

template <std::size_t N>
Module open_first(const char* const (&names)[N]) {
    for (const char* name : names)
        if (name)
            if (Module m = open_module(name))
                return m;
    return nullptr;
}

// Resolves a GL function by name against whichever API owns the current
// context (EGL, or the platform's desktop GL loader).
class Resolver {
public:
    Resolver() {
        m_egl = open_first(kEGL_LIBS);
        if (m_egl) {
            m_egl_proc    = reinterpret_cast<ProcLookup>(symbol(m_egl, "eglGetProcAddress"));
            const auto cur = reinterpret_cast<void* (*)()>(symbol(m_egl, "eglGetCurrentContext"));
            m_egl_current = m_egl_proc && cur && cur() != nullptr;
        }
        m_gl = open_first(kDESKTOP_GL_LIBS);
#ifdef _WIN32
        m_desktop_proc = reinterpret_cast<ProcLookup>(symbol(m_gl, "wglGetProcAddress"));
#elif !defined(__APPLE__)
        m_desktop_proc = reinterpret_cast<ProcLookup>(symbol(m_gl, "glXGetProcAddressARB"));
        if (!m_desktop_proc)
            m_desktop_proc = reinterpret_cast<ProcLookup>(symbol(m_gl, "glXGetProcAddress"));
#endif
    }

    [[nodiscard]] void* operator()(const char* name) const {
        if (m_egl_current) {
            if (void* p = m_egl_proc(name); is_valid(p))
                return p;
        }
        if (m_desktop_proc) {
            if (void* p = m_desktop_proc(name); is_valid(p))
                return p;
        }
        // Core OpenGL 1.x functions are exported by the library itself.
        if (void* p = symbol(m_gl, name); is_valid(p))
            return p;
        if (m_egl_proc) {
            if (void* p = m_egl_proc(name); is_valid(p))
                return p;
        }
        return nullptr;
    }

private:
    Module m_egl             = nullptr;
    Module m_gl              = nullptr;
    ProcLookup m_egl_proc     = nullptr;
    ProcLookup m_desktop_proc = nullptr;
    bool m_egl_current        = false;
};

}  // namespace

bool load(Api& api) {
    const Resolver resolve;
    bool ok = true;
    std::string name;

#define BIV_GL_LOAD(fn, ret, args)                                                                             \
    name         = "gl" #fn;                                                                                   \
    api.fn       = reinterpret_cast<ret(BIV_GLAPI*) args>(resolve(name.c_str()));                              \
    ok           = ok && api.fn != nullptr;
    BIV_GL_FUNCTIONS(BIV_GL_LOAD)
#undef BIV_GL_LOAD

#define BIV_GL_LOAD(fn, ret, args)                                                                             \
    name         = "gl" #fn;                                                                                   \
    api.fn       = reinterpret_cast<ret(BIV_GLAPI*) args>(resolve(name.c_str()));
    BIV_GL_VAO_FUNCTIONS(BIV_GL_LOAD)
#undef BIV_GL_LOAD

    return ok;
}

}  // namespace biv::gl
