#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "app.h"  // generated from ui/app.slint by slint_target_sources()

namespace biv {

enum class ToastKind : int { Info, Success, Error, Warning };

// Short-lived notifications shown in the window's bottom-right corner.
class ToastQueue {
public:
    explicit ToastQueue(slint::ComponentHandle<AppWindow> window);

    // Shows a toast with `text`. A non-zero `stars` (1-5) appends a star
    // rating display. With a non-empty `action_label`, the toast gets a
    // button that runs `on_action` and dismisses the toast. `duration_ms`
    // of 0 uses the default display time. `kind` selects the toast color.
    void show(const std::string& text, ToastKind kind = ToastKind::Info, int stars = 0,
        const std::string& action_label = {}, std::function<void()> on_action = {},
        int duration_ms = 0);

private:
    void dismiss(int id);

    slint::ComponentHandle<AppWindow> m_window;
    std::shared_ptr<slint::VectorModel<ToastEntry>> m_model;
    std::unordered_map<int, std::function<void()>> m_actions;
    int m_next_id = 1;
};

}  // namespace biv
