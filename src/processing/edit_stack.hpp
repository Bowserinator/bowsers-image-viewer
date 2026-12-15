#pragma once

// Non-destructive image edit actions, history stack, and multithreaded evaluator.

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "util/color.hpp"

namespace biv::edit {

inline constexpr std::size_t kEDIT_CHANNEL_COUNT = 4;
inline constexpr std::size_t kLUT_SIZE           = 256;
inline constexpr std::size_t kMAX_CURVE_POINTS   = 16;

enum class ColorSpace {
    Rgb,
    Hcl,
    Hsv,
};

struct CurvePoint {
    float x = 0.0f;
    float y = 0.0f;

    bool operator==(const CurvePoint&) const = default;
};

struct CropRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const CropRect&) const = default;
};

struct CropEdit {
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const CropEdit&) const = default;
};

struct BrightnessContrastEdit {
    float brightness = 0.0f;  // [-100, 100]
    float gamma      = 1.0f;  // [0.1, 5.0]
    float contrast   = 0.0f;  // [-100, 100]

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const BrightnessContrastEdit&) const = default;
};

struct HsvEdit {
    float hue        = 0.0f;  // [-180, 180] degrees
    float saturation = 0.0f;  // [-100, 100]
    float value      = 0.0f;  // [-100, 100]

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const HsvEdit&) const = default;
};

struct CurvesEdit {
    ColorSpace space = ColorSpace::Rgb;
    std::array<std::vector<CurvePoint>, kEDIT_CHANNEL_COUNT> channels;

    CurvesEdit();
    void reset_channel(std::size_t channel);
    void reset_all();
    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const CurvesEdit&) const = default;
};

struct ChannelLevels {
    float in_black  = 0.0f;  // [0, 1]
    float gamma     = 1.0f;  // [0.1, 10.0]
    float in_white  = 1.0f;  // [0, 1]
    float out_black = 0.0f;  // [0, 1]
    float out_white = 1.0f;  // [0, 1]

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const ChannelLevels&) const = default;
};

struct LevelsEdit {
    ColorSpace space = ColorSpace::Rgb;
    std::array<ChannelLevels, kEDIT_CHANNEL_COUNT> channels{};

    void reset_channel(std::size_t channel);
    void reset_all();
    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const LevelsEdit&) const = default;
};

struct ColorBalanceEdit {
    float red                = 0.0f;  // [-100, 100]
    float green              = 0.0f;  // [-100, 100]
    float blue               = 0.0f;  // [-100, 100]
    bool preserve_luminosity = true;

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const ColorBalanceEdit&) const = default;
};

struct VibranceEdit {
    float vibrance   = 0.0f;  // [-100, 100]
    float saturation = 0.0f;  // [-100, 100]

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const VibranceEdit&) const = default;
};

enum class ResizeMethod {
    BicubicSmoother,
    BicubicSharper,
    Bicubic,
    Bilinear,
    Nearest,
};

struct ResizeEdit {
    int width           = 0;
    int height          = 0;
    ResizeMethod method = ResizeMethod::BicubicSmoother;

    [[nodiscard]] bool is_identity() const noexcept;
    bool operator==(const ResizeEdit&) const = default;
};

using EditAction = std::variant<
    CropEdit,
    BrightnessContrastEdit,
    HsvEdit,
    CurvesEdit,
    LevelsEdit,
    ColorBalanceEdit,
    VibranceEdit,
    ResizeEdit>;

[[nodiscard]] bool is_identity(const EditAction& action) noexcept;
[[nodiscard]] CropRect crop_rect(int width, int height, const CropEdit& crop) noexcept;

// Size after changing one side of a resize, optionally keeping the aspect ratio
// of `base_w` x `base_h`. Always within the supported image size limits.
[[nodiscard]] std::pair<int, int> resize_dimensions(
    int base_w, int base_h, int value, bool set_width, int other, bool keep_aspect) noexcept;

[[nodiscard]] std::pair<int, int> edited_dimensions(
    int width, int height,
    const std::vector<EditAction>& actions,
    const std::optional<EditAction>& preview = std::nullopt) noexcept;

class EditHistory {
public:
    void push(EditAction action);
    bool undo();
    bool redo();
    void clear();
    void mark_saved() noexcept { m_saved_state_id = m_state_id; }

    [[nodiscard]] bool can_undo() const noexcept { return !m_actions.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !m_redo.empty(); }
    [[nodiscard]] bool is_dirty() const noexcept { return !m_actions.empty() && m_state_id != m_saved_state_id; }
    [[nodiscard]] const std::vector<EditAction>& actions() const noexcept { return m_actions; }

private:
    std::vector<EditAction> m_actions;
    std::vector<EditAction> m_redo;
    std::vector<std::uint64_t> m_state_stack{0};
    std::vector<std::uint64_t> m_redo_state_ids;
    std::uint64_t m_next_state_id  = 1;
    std::uint64_t m_state_id       = 0;
    std::uint64_t m_saved_state_id = 0;
};

[[nodiscard]] std::array<float, kLUT_SIZE> build_curve_lut(const std::vector<CurvePoint>& points);
[[nodiscard]] std::array<float, kLUT_SIZE> build_levels_lut(const ChannelLevels& levels);

[[nodiscard]] std::string build_curve_svg_path(const std::vector<CurvePoint>& points, float width, float height);
[[nodiscard]] std::string build_channel_histogram_path(
    const colors::RgbaBuffer& image, ColorSpace space, int channel, float width, float height);

[[nodiscard]] colors::RgbaBuffer apply_edit_action(const colors::RgbaBuffer& src, const EditAction& action);
[[nodiscard]] colors::RgbaBuffer apply_edit_stack(
    const colors::RgbaBuffer& original,
    const std::vector<EditAction>& actions,
    const std::optional<EditAction>& preview = std::nullopt);

}  // namespace biv::edit
