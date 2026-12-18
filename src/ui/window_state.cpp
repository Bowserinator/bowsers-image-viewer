#include "ui/window_state.hpp"

#include <algorithm>
#include <cmath>

#include "butil/str.hpp"
#include "config.hpp"
#include "util/screen.hpp"

namespace biv {
namespace {

constexpr int kINITIAL_SETTLE_TICKS = 4;
constexpr float kMAX_CLI_WIDTH      = 3840.0f;
constexpr float kMAX_CLI_HEIGHT     = 2160.0f;

// Offset from a window's top-left into its title bar, used to check that a
// saved position still leaves the window reachable.
constexpr int kTITLE_PROBE_X = 64;
constexpr int kTITLE_PROBE_Y = 16;

}  // namespace

WindowStateController::WindowStateController(slint::Window& window, WindowBounds bounds)
    : m_window(window), m_bounds(bounds), m_saved_w(bounds.default_w), m_saved_h(bounds.default_h) {}

float WindowStateController::current_scale() const {
    const float s = m_window.scale_factor();
    return s > 0.0f ? s : 1.0f;
}

std::optional<slint::LogicalSize> WindowStateController::monitor_logical_size() const {
    platform::ScreenSize px;
#if defined(_WIN32)
    const auto pos = m_window.position();
    px             = platform::work_area_at_px(pos.x, pos.y);
    if (!px.valid)
        px = platform::primary_work_area_px();
#else
    px = platform::primary_work_area_px();
#endif
    if (!px.valid || px.width < 1.0f || px.height < 1.0f)
        return std::nullopt;
    const float scale = current_scale();
    return slint::LogicalSize({px.width / scale, px.height / scale});
}

void WindowStateController::apply_clamped_logical_size(float logical_w, float logical_h) {
    if (const auto mon = monitor_logical_size()) {
        logical_w = std::min(logical_w, static_cast<float>(mon->width));
        logical_h = std::min(logical_h, static_cast<float>(mon->height));
    }
    logical_w = std::max(logical_w, m_bounds.min_w);
    logical_h = std::max(logical_h, m_bounds.min_h);

    const float scale = current_scale();
    const auto cur_px = m_window.size();
    const float cur_w = static_cast<float>(cur_px.width) / scale;
    const float cur_h = static_cast<float>(cur_px.height) / scale;
    if (std::abs(logical_w - cur_w) > 0.5f || std::abs(logical_h - cur_h) > 0.5f)
        m_window.set_size(slint::LogicalSize({logical_w, logical_h}));
}

void WindowStateController::load_from_store(const Store& store) {
    if (auto v = store.get(kSTORE_KEY_WINDOW_WIDTH)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            m_saved_w = static_cast<float>(*n);
    }
    if (auto v = store.get(kSTORE_KEY_WINDOW_HEIGHT)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            m_saved_h = static_cast<float>(*n);
    }
    if (auto v = store.get(kSTORE_KEY_WINDOW_SCALE)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            m_saved_scale = static_cast<float>(*n);
    }

    bool have_x = false;
    bool have_y = false;
    if (auto v = store.get(kSTORE_KEY_WINDOW_X)) {
        if (auto n = butil::str_to<int>(*v)) {
            m_saved_x = *n;
            have_x    = true;
        }
    }
    if (auto v = store.get(kSTORE_KEY_WINDOW_Y)) {
        if (auto n = butil::str_to<int>(*v)) {
            m_saved_y = *n;
            have_y    = true;
        }
    }
    m_has_saved_pos = have_x && have_y && platform::point_on_screen_px(
                                              static_cast<long>(m_saved_x) + kTITLE_PROBE_X,
                                              static_cast<long>(m_saved_y) + kTITLE_PROBE_Y);

    if (auto v = store.get(kSTORE_KEY_WINDOW_MAXIMIZED)) {
        if (auto b = butil::str_to<bool>(*v))
            m_saved_maximized = *b;
    }

    // Legacy store entries before logical-size saving stored physical pixels
    // alongside window_scale; detect and normalize oversized values smoothly.
    const float scale = current_scale();
    if (m_saved_scale > 1.01f) {
        if (const auto mon = monitor_logical_size()) {
            if (m_saved_w > mon->width * 1.05f || m_saved_h > mon->height * 1.05f) {
                m_saved_w /= m_saved_scale;
                m_saved_h /= m_saved_scale;
            }
        }
    }
    m_saved_scale = scale;
}

void WindowStateController::apply_initial_restore() {
    // Always position and size BEFORE maximizing so Windows never unmaximizes
    // due to a subsequent SetWindowPos call.
    if (!m_window.is_maximized()) {
        if (m_has_saved_pos)
            m_window.set_position(slint::PhysicalPosition({m_saved_x, m_saved_y}));
        apply_clamped_logical_size(m_saved_w, m_saved_h);
    }

    m_phase        = RestorePhase::PendingInitial;
    m_settle_ticks = kINITIAL_SETTLE_TICKS;
}

void WindowStateController::set_forced_size(float logical_w, float logical_h) {
    logical_w         = std::clamp(logical_w, m_bounds.min_w, kMAX_CLI_WIDTH);
    logical_h         = std::clamp(logical_h, m_bounds.min_h, kMAX_CLI_HEIGHT);
    m_saved_w         = logical_w;
    m_saved_h         = logical_h;
    m_saved_maximized = false;
    m_saved_scale     = current_scale();
    if (m_window.is_maximized())
        m_window.set_maximized(false);
    apply_clamped_logical_size(logical_w, logical_h);
}

void WindowStateController::set_fullscreen(bool fullscreen) {
    if (m_fullscreen == fullscreen)
        return;
    m_fullscreen = fullscreen;
    m_window.set_fullscreen(fullscreen);
}

bool WindowStateController::tick() {
    if (m_phase == RestorePhase::PendingInitial) {
        if (m_settle_ticks > 0) {
            --m_settle_ticks;
            return false;
        }
        if (m_saved_maximized) {
            if (!m_window.is_maximized())
                m_window.set_maximized(true);
            m_maximize_grace = kMAXIMIZE_GRACE_TICKS;
            m_phase          = RestorePhase::WaitingForMaximize;
        } else {
            // Re-apply clamped size once mapped in case initial scale_factor updated.
            if (!m_window.is_maximized())
                apply_clamped_logical_size(m_saved_w, m_saved_h);
            m_phase = RestorePhase::Live;
        }
        m_last_maximized = m_window.is_maximized();
        return false;
    }

    if (m_phase == RestorePhase::WaitingForMaximize) {
        if (m_window.is_maximized()) {
            m_last_maximized = true;
            m_phase          = RestorePhase::Live;
            return false;
        }
        if (m_maximize_grace > 0) {
            --m_maximize_grace;
            return false;
        }
        m_phase = RestorePhase::Live;
    }

    // Never record maximized or fullscreen bounds as normal window geometry.
    if (m_fullscreen || m_window.is_fullscreen())
        return false;

    const bool maximized = m_window.is_maximized();
    const bool changed   = maximized != m_last_maximized;
    m_last_maximized     = maximized;
    m_saved_maximized    = maximized;
    if (!maximized && !m_window.is_minimized())
        record_live_geometry();
    return changed;
}

void WindowStateController::record_live_geometry() {
    const float scale = current_scale();
    const auto px     = m_window.size();
    const float w     = static_cast<float>(px.width) / scale;
    const float h     = static_cast<float>(px.height) / scale;
    if (w >= m_bounds.min_w && h >= m_bounds.min_h) {
        m_saved_w     = w;
        m_saved_h     = h;
        m_saved_scale = scale;
    }
    const auto pos  = m_window.position();
    m_saved_x       = pos.x;
    m_saved_y       = pos.y;
    m_has_saved_pos = true;
}

void WindowStateController::save_to_store(Store& store) const {
    if (m_saved_w >= m_bounds.min_w && m_saved_h >= m_bounds.min_h) {
        store.set(kSTORE_KEY_WINDOW_WIDTH, std::to_string(static_cast<int>(std::lround(m_saved_w))));
        store.set(kSTORE_KEY_WINDOW_HEIGHT, std::to_string(static_cast<int>(std::lround(m_saved_h))));
        store.set(kSTORE_KEY_WINDOW_SCALE, std::to_string(m_saved_scale));
    }
    if (m_has_saved_pos) {
        store.set(kSTORE_KEY_WINDOW_X, std::to_string(m_saved_x));
        store.set(kSTORE_KEY_WINDOW_Y, std::to_string(m_saved_y));
    }
    store.set(kSTORE_KEY_WINDOW_MAXIMIZED, m_saved_maximized ? "true" : "false");
}

}  // namespace biv
