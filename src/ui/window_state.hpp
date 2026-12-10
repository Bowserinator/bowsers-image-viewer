#pragma once

// Window geometry persistence, restoration, HiDPI clamping, and fullscreen
// state tracking.

#include <optional>
#include <slint.h>

#include "util/store.hpp"

namespace biv {

struct WindowBounds {
    float default_w = 1280.0f;
    float default_h = 800.0f;
    float min_w     = 480.0f;
    float min_h     = 320.0f;
};

class WindowStateController {
public:
    WindowStateController(slint::Window& window, WindowBounds bounds);

    void load_from_store(const Store& store);
    void save_to_store(Store& store) const;

    // Applies initial position/size and defers maximize until the window is mapped.
    void apply_initial_restore();

    // Forces an explicit logical window size (e.g. --size CLI argument).
    void set_forced_size(float logical_w, float logical_h);

    // Polled periodically from the UI timer. Returns true when maximized state toggled.
    [[nodiscard]] bool tick();

    [[nodiscard]] float saved_logical_w() const noexcept { return m_saved_w; }
    [[nodiscard]] float saved_logical_h() const noexcept { return m_saved_h; }

    [[nodiscard]] bool is_fullscreen() const noexcept { return m_fullscreen; }
    void set_fullscreen(bool fullscreen);
    void toggle_fullscreen() { set_fullscreen(!m_fullscreen); }

private:
    enum class RestorePhase { PendingInitial, WaitingForMaximize, Live };

    [[nodiscard]] float current_scale() const;
    [[nodiscard]] std::optional<slint::LogicalSize> monitor_logical_size() const;
    void apply_clamped_logical_size(float logical_w, float logical_h);
    void record_live_geometry();

    slint::Window& m_window;
    WindowBounds m_bounds;

    RestorePhase m_phase   = RestorePhase::PendingInitial;
    int m_settle_ticks     = 0;
    int m_maximize_grace   = 0;

    float m_saved_w        = 1280.0f;
    float m_saved_h        = 800.0f;
    int m_saved_x          = 0;
    int m_saved_y          = 0;
    bool m_has_saved_pos   = false;
    float m_saved_scale    = 1.0f;
    bool m_saved_maximized = false;
    bool m_last_maximized  = false;
    bool m_fullscreen      = false;
};

}  // namespace biv
