#include "resize.hpp"

// The only translation unit that compiles stb_image_resize2.
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb/stb_image_resize2.h>

namespace biv::channel {

bool resize_rgba_srgb(
    const std::uint8_t* rgba, int width, int height, std::size_t stride, std::uint8_t* out, int out_w, int out_h) {
    return stbir_resize_uint8_srgb(rgba, width, height, static_cast<int>(stride), out, out_w, out_h, 0, STBIR_RGBA) !=
           nullptr;
}

}  // namespace biv::channel
