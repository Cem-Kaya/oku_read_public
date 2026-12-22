#pragma once
#include "process.hpp"
#include "process_deadline.hpp"
#include "read_failure.hpp"
#include <okuread/app/session.hpp>
#include <okuread/prototype/native_snapshot_wire.hpp>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace okuread::native_app {
inline constexpr UINT document_closed_message=WM_APP+134,document_refresh_message=WM_APP+135;
inline constexpr UINT document_activate_message=WM_APP+137;
// The document process reports its (non-excluded) system menu loops.
inline constexpr UINT document_exposure_message=WM_APP+138;
// The person finished moving or resizing the document (process id, generation).
inline constexpr UINT document_moved_message=WM_APP+139;
// Requests carry (document PID, generation). The tray applies them in order
// and posts the resulting point size back with its own PID.
inline constexpr UINT document_size_smaller_message=WM_APP+180,document_size_larger_message=WM_APP+181,
                      document_size_reset_message=WM_APP+182,document_size_applied_message=WM_APP+183;
inline constexpr int document_default_size=24,document_min_size=12,document_max_size=72,document_size_step=2;
// The document reports where the reader is: caret (low 32 bits of WPARAM) and
// the first character of the first visible line (high 32 bits); LPARAM holds
// the document's process id (high 32 bits) and its generation's low 32 bits. Posted when the place settles, when the window loses activation,
// before its own Refresh and on close; never a timer (Opus, round 4).
inline constexpr UINT document_place_message=WM_APP+144;
// Header flags: 1 screenshots, 2 activate, 4 dark, 8 high contrast.
// 16: the latest read failed; 32: there is no snapshot text, and the body is
// the strip's own line for what happened ("No text found · Refresh to try again").
// Bits 6..9: why the latest read failed (prototype::document_failure_bits), so
// Read document repeats the strip's own line (Opus, UI round 5).
// Bit 10: capturable through the Settings switch (decision 0025): flag 1 without the
// screenshot-testing badge and title note.
inline constexpr std::uint32_t document_flag_stale=16U,document_flag_no_text=32U,document_flags_all=63U,document_flag_quiet_capture=1024U;
struct DocumentHeader {
    // "OND3": the 56-byte header that carries the summary facts and the place.
    std::uint32_t magic{0x33444e4f},characters{},owner_pid{},flags{};
    std::uint64_t owner_window{},generation{};
    // What the summary line says: the snapshot's own counts and when it was
    // published (FILETIME, UTC). Never recognized text.
    std::uint32_t words{},lines{};std::uint64_t read_time{};
    // Where the reader was in this same snapshot: caret and the first
    // character of the first visible line. The document clamps both.
    std::uint32_t caret{},top{};
};
static_assert(sizeof(DocumentHeader)==56);
static_assert(sizeof(wchar_t)==native_snapshot_wire::document_character_bytes);
// stale: the latest read failed and this is the earlier text (header flag 16).
// no_text: nothing to show; the text is a notice in the strip's words (flag 32).
// text_scale: the Windows text scale (percent) that the document's controls follow.
// failure: why the latest read failed, when it did.
// quiet_capture: screenshots are allowed by the Settings switch, so no testing badge.
struct DocumentFacts {std::uint32_t words{},lines{};std::uint64_t read_time{};bool stale{},no_text{};std::uint32_t caret{},top{};int text_scale{100};std::optional<prototype::WorkflowFailure> failure;bool quiet_capture{};};
// Where the person left the document window, in screen pixels. Kept for the
// session so Refresh, a failed read and Read document reopen it in place.
struct DocumentPlacement {int left{},top{},width{},height{};};
class Document final {
    struct Content{std::wstring text;std::uint64_t generation{};bool screenshots{},activate{},dark{},high_contrast{};int points{document_default_size};DocumentFacts facts;};
    HWND owner_{};bool private_{};int default_points_;std::filesystem::path directory_;
    std::mutex mutex_;std::condition_variable changed_;std::optional<Content> desired_;std::optional<DocumentPlacement> placement_;
    std::uint64_t revision_{},settled_{},focus_revision_{};bool stop_{},ready_{};
    std::atomic<DWORD> pid_{},last_pid_{},previous_pid_{};std::atomic<std::uint64_t> generation_{};
    prototype::ProcessDeadline deadline_;std::thread thread_;
    void run() noexcept;
public:
    Document(HWND owner,bool isolated,int default_points,std::filesystem::path directory);
    ~Document();
    void show(std::wstring text,std::uint64_t generation,bool screenshots,int points,bool activate=true,bool dark=false,bool high_contrast=false,DocumentFacts facts={});
    void set_points(int points);
    void hide() noexcept;
    bool hide_and_wait(); // Only a broker thread may wait; never a GUI callback.
    // GUI thread: read the open document's rectangle after the person moved it.
    std::optional<DocumentPlacement> note_placement();
    void place(std::optional<DocumentPlacement> value){std::lock_guard lock(mutex_);placement_=value;}
    bool owns(DWORD process) const noexcept{return process && pid_.load()==process;}
    bool accepts(DWORD process,std::uint64_t generation) const noexcept{return owns(process) && generation_.load()==generation;}
    // A place report may arrive after hide() (it is sent on close), so it is
    // checked against the last document process, not only the open one.
    bool reported_by(DWORD process,std::uint64_t generation) const noexcept{return process && (last_pid_.load()==process || previous_pid_.load()==process) && generation_.load()==generation;}
    DWORD pid() const noexcept{return pid_;}
};
} // namespace okuread::native_app
