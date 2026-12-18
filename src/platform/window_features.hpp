#pragma once

// Capabilities of the windowing platform that vary between desktops.

#include <cstdlib>
#include <string>
#include <string_view>

namespace biv::platform {

// Name of the windowing platform when it cannot keep a window above others,
// or an empty string when that is supported.
inline std::string always_on_top_unsupported_platform() {
#if defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* backend = std::getenv("WINIT_UNIX_BACKEND");
    if (wayland && *wayland && !(backend && std::string_view(backend) == "x11"))
        return "Wayland";
#endif
    return {};
}

}  // namespace biv::platform
