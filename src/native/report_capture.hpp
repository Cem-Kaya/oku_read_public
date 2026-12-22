#pragma once
// Report an issue: one comparison image on the clipboard (decision 0027).
//
// A fresh Windows.Graphics.Capture image of every enabled display, taken with
// OkuRead's windows excluded, is shown twice in one picture: the original on
// top, and below it the same pixels with OkuRead's visible drawing planes
// composited from their existing bitmaps. The picture is placed on the
// clipboard as PNG and DIB for a single Ctrl+V into the GitHub issue draft,
// marked to stay out of clipboard history and cloud clipboard.
//
// This path is separate from OCR: it never starts a read, never touches an
// OCR frame or the worker, saves no file and makes no network request.
#include <windows.h>

namespace okuread::native_ui
{
struct Application;

// Numeric outcome, also stored on the controls window as the
// "OkuRead.Report.CaptureResult" property (no pixels or text).
enum class ReportCapture : unsigned
{
    copied = 1,
    private_desktop,     // isolated or private test desktop: never captures
    not_ready,           // closing, reading, publishing or not on the UI thread
    dpi_unaware,         // desktop coordinates would not be physical pixels
    not_excluded,        // a visible OkuRead window lacks WDA_EXCLUDEFROMCAPTURE
    composition_pending, // DwmFlush did not finish within its bound
    displays,            // display inventory unavailable or out of bounds
    capture_unavailable, // Windows.Graphics.Capture unsupported or refused
    capture_timeout,     // a display produced no frame within the bound
    display_changed,     // a frame did not match its display, or a display closed
    readback,            // the frame could not be read within its bound
    drawing_changed,     // a visible drawing plane no longer matches its bitmap, or a read started
    drawing_unsupported, // a visible per-line plane keeps no copy of its pixels
    exposure_changed,    // an OkuRead window may have been composed during capture
    too_large,           // no encoding fits GitHub's image size limit
    encoding,            // PNG/DIB preparation failed
    clipboard,           // the clipboard could not be opened or written
    memory,              // an allocation failed
    unexpected,
};

// Called on the UI thread after the person explicitly asked for screenshots,
// with OCR idle, a stable visible presentation and capture exclusion verified
// on OkuRead's windows. Re-checks what it can and fails closed: on any failure
// it leaves no partial image on the clipboard and wipes its own buffers.
// Blocks the UI thread for a bounded time (frame, flush, readback and
// clipboard waits are each bounded).
[[nodiscard]] ReportCapture copy_report_screenshots(Application &app) noexcept;
} // namespace okuread::native_ui
