#include "toast.hpp"

#include <utility>

namespace biv {

ToastQueue::ToastQueue(slint::ComponentHandle<AppWindow> window)
    : m_window(std::move(window)), m_model(std::make_shared<slint::VectorModel<ToastEntry>>()) {
    m_window->set_toasts(m_model);
    m_window->on_request_toast_expired([this](int id) { dismiss(id); });
    m_window->on_request_toast_action([this](int id) {
        std::function<void()> action;
        if (auto it = m_actions.find(id); it != m_actions.end())
            action = std::move(it->second);
        dismiss(id);
        if (action)
            action();
    });
}

void ToastQueue::show(const std::string& text, ToastKind kind, int stars,
    const std::string& action_label, std::function<void()> on_action, int duration_ms) {
    const int id = m_next_id++;
    ToastEntry entry;
    entry.id          = id;
    entry.text        = slint::SharedString(text);
    entry.kind        = static_cast<int>(kind);
    entry.rating      = stars;
    entry.action_text = slint::SharedString(action_label);
    entry.duration_ms = duration_ms;
    if (on_action)
        m_actions[id] = std::move(on_action);
    m_model->push_back(std::move(entry));
}

void ToastQueue::dismiss(int id) {
    m_actions.erase(id);
    for (std::size_t i = 0; i < m_model->row_count(); ++i) {
        if (m_model->row_data(i)->id == id) {
            m_model->erase(i);
            return;
        }
    }
}

}  // namespace biv
