#pragma once
#include "snapshot.hpp"
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <memory>
#include <functional>
#include "reading_view.hpp"

namespace okuread::prototype {
struct LayoutMeasurement { bool complete{};double preparation_ms{};std::array<double,4> stage_ms{};unsigned shaped_words{},shape_cache_hits{},drawable_words{},accessible_characters{};double accessibility_ms{};unsigned documents{};double cluster_preparation_ms{}; };
struct ShellDiagnostics {
    unsigned announcements{},progress_messages{},announcement_failures{},stream_failures{},visual_failures{},worker_deadline_terminations{};
    // Receive stages: 1 header, 2 snapshot decode, 3 acceptance,
    // 4 publication, 5 completion, 6 event decode, 7 event handling.
    unsigned protocol_failures{},publication_failures{},accepted_results{},result_words{},drawable_words{};
    unsigned last_failure_stage{},last_failure_code{},last_failure_offset{},last_failure_bytes{};
    unsigned planned_words{},spatial_words{},visible_plate_candidates{},overlay_paint_events{},masked_monitors{};
    unsigned cluster_windows{},cluster_omitted_words{};
    double publication_ms{},close_hide_ms{};ReadingView::Measurement reading;
};
struct FixtureFaults { bool visual_failure{},stream_failure{},announcement_failure{},invalid_result{};unsigned request_deadline_ms{};std::function<void()> during_publication,before_clear,before_dispatch; };
class Shell final:public QObject,public QAbstractNativeEventFilter {
public:
    // isolated_desktop is a background-test seam: the normal windows, but only
    // on a verified private non-input desktop, with the generated protocol
    // worker and no hotkeys, tray icon or persisted preferences.
    explicit Shell(bool offscreen_fixture=false,bool isolated_desktop=false);~Shell() override;
    void show_controls(bool activate=true);
    void refresh();void close_overlay() noexcept;void prepare();void quit() noexcept;
    bool nativeEventFilter(const QByteArray&,void*,qintptr*) override;
    bool eventFilter(QObject*,QEvent*) override;
    // Headless acceptance seams: real widgets/protocol/process supervision,
    // generated metadata only, with desktop registration/windows disabled.
    [[nodiscard]] bool has_snapshot() const;
    [[nodiscard]] bool worker_running() const;
    [[nodiscard]] QString status() const;
    [[nodiscard]] QString document() const;
    [[nodiscard]] bool accessible_contract() const;
    bool allow_screenshots(bool enabled);
    [[nodiscard]] bool screenshots_allowed() const;
    bool enable_on_screen_reading(bool enabled);
    [[nodiscard]] bool qualification_capture_policy() const;
    void fixture_worker_stalls(bool enabled,bool chatty=false);
    bool fixture_render(const QString& directory,int point_size);
    [[nodiscard]] const Snapshot* qualification_snapshot() const;
    [[nodiscard]] bool qualification_window_recipe() const;
    [[nodiscard]] std::vector<LayoutMeasurement> qualification_layout() const;
    [[nodiscard]] double qualification_font_preparation_ms() const;
    std::uintptr_t qualification_reading_window(bool hidden_native_fixture=false);
    [[nodiscard]] bool qualification_reading_closed() const;
    [[nodiscard]] bool qualification_session_open() const;
    [[nodiscard]] bool qualification_request_failed() const;
    [[nodiscard]] ShellDiagnostics diagnostics() const;
    [[nodiscard]] std::uint32_t qualification_worker_pid() const;
    void fixture_faults(FixtureFaults faults);
    bool fixture_retry_document();
    // Opt-in qualification telemetry contains only numeric own-window state.
    void qualification_diagnostics();
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
