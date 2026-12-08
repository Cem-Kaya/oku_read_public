#pragma once
#include <QString>
#include <cstdint>
#include <functional>
#include <memory>

namespace okuread::prototype {
// A real Windows RichEdit HWND, rather than painted text or a Qt text proxy.
// The system supplies its UIA Text/Value patterns and MSAA text interface.
// Construction and generated tests keep the window hidden; only show() opens it.
class ReadingView final {
public:
    struct Actions { std::function<void()> refresh,review_changed,closed;std::function<void(int)> resize_font;std::function<void()> failed,settled,geometry_changed; };
    struct Measurement { double streaming_ms{},verification_ms{},formatting_ms{},paint_ms{};unsigned callback_failures{},verification_failures{},display_characters{},native_characters{},paint_events{};bool document_verified{},foreground{},child_focus{}; };
    explicit ReadingView(Actions actions);
    ~ReadingView();
    bool set_document(const QString& text) noexcept;
    [[nodiscard]] const QString& document() const;
    [[nodiscard]] bool mutation_active() const;
    bool set_title(const QString& title) noexcept;
    void set_review(bool enabled);
    [[nodiscard]] bool review() const;
    bool set_font(int points,const QString& family) noexcept;
    bool show();void hide() noexcept;
    [[nodiscard]] Measurement measurement() const;
    void fixture_fail_next_stream();
    [[nodiscard]] std::uintptr_t handle() const;
    [[nodiscard]] bool contract() const;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
