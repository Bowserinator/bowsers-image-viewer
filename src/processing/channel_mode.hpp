#pragma once

#include <cstddef>

#include "config.hpp"

namespace biv::channel {

// Analysis views the image can be shown through.
enum class Mode {
    RGB,
    Luminance,
    Saturation,
    SatHue,
    ChannelR,
    ChannelG,
    ChannelB,
    SobelEdge,
    Dog,
    Invert,
    AdaptiveBinary,
    Superpixels,
    HighPass,
    Lsb,
    Alpha,
    Median,
    Clahe,
    Threshold,
    HueSweep,
    LumSweep,
    ColorBlindness,
    Notan
};
inline constexpr std::size_t kCHANNEL_MODE_COUNT = static_cast<std::size_t>(Mode::Notan) + 1;

// Kinds of colour vision deficiency that can be simulated.
enum class ColorBlindType { Deutan, Protan, Tritan };

// Adjustable settings of the views that have any. Each view reads only its
// own fields.
struct Params {
    // High pass: radius of the blur that is subtracted, in pixels.
    float high_pass_radius = static_cast<float>(kBLUR_FILTER_SIGMA);
    // Difference of Gaussians: the two blur radii, in pixels.
    float dog_fine   = static_cast<float>(kDOG_FINE_SIGMA);
    float dog_coarse = static_cast<float>(kDOG_COARSE_SIGMA);
    // Sobel edges: radius of the smoothing applied first, in pixels.
    float sobel_smoothing = static_cast<float>(kSOBEL_BLUR_SIGMA);
    // Adaptive binarization: neighbourhood size as a percentage of the
    // image's shorter side, and how far below the local mean counts as white.
    float adaptive_block_percent = 2.0f;
    float adaptive_offset        = 4.0f;
    // Superpixels.
    int superpixel_count         = static_cast<int>(kSUPERPIXEL_COUNT);
    int superpixel_iterations    = kSLIC_ITERATIONS;
    float superpixel_compactness = 0.15f;
    // LSB: which bit plane to show (0 = least significant).
    int lsb_bit = 0;
    // Median: neighbourhood radius in pixels (kernel is 2r+1 wide).
    int median_radius = 1;
    // CLAHE: tile edge in pixels and the contrast clip limit.
    int clahe_tile     = 64;
    float clahe_clip   = 3.0f;
    // Threshold: cut-off value, and whether to compare luminance rather than
    // the brightest channel.
    int threshold_value = 128;
    bool threshold_luma = true;
    // Hue sweep: centre and width of the visible hue range in degrees, and
    // whether pixels outside it vanish instead of fading.
    float hue_center      = 0.0f;
    float hue_width       = 60.0f;
    bool hue_hide_outside = false;
    // Luminance sweep: the same for luminance in [0, 255].
    float lum_center      = 128.0f;
    float lum_width       = 64.0f;
    bool lum_hide_outside = false;
    // Colour blindness: which deficiency to simulate.
    ColorBlindType color_blind_type = ColorBlindType::Deutan;
    // Notan posterize: number of tone levels.
    int notan_levels = 2;

    bool operator==(const Params&) const = default;
};

}  // namespace biv::channel
