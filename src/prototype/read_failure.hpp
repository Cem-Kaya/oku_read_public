#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace okuread::prototype
{
// Why a read did not finish, named the way the person can act on it (Opus,
// UI round 5). The worker's messages below are the ones it already sends; the
// broker names a cause from them or from how the worker exited. Every surface
// (strip, tray, speech, Read document) uses failure_line(), so they agree.
// No recognized text, path or vendor code ever reaches these lines.
enum class WorkflowFailure : std::uint8_t
{
    ocr_worker,
    invalid_result,
    capture_exclusion,
    incomplete_capture,
    nvidia_gpu,      // No NVIDIA GPU, or its driver is missing or too old.
    monitor_gpu,     // No compatible graphics or capture device was available.
    gpu_memory,      // Not enough free GPU memory for the models or a monitor's image.
    display_changed, // The monitors changed while the screen was read.
    timed_out,       // The read passed its time limit and was stopped.
    setup,           // One-time setup stopped with no named cause; finished steps are kept.
    setup_cancelled, // The person cancelled one-time setup.
    files,           // An installed model or runtime file is missing or changed (Fable, Neon).
    gpu_fault,       // The worker ended itself after a GPU error (exit code 3).
    reader_lost,     // The link to the reading process is gone; only a restart helps (Fable).
    hybrid_capture   // Windows did not deliver this display on the NVIDIA device.
};
inline constexpr unsigned workflow_failure_count = 15;

// The worker's own failure messages that name a cause. capture.cpp and
// worker_main.cpp throw these exact strings.
namespace worker_message
{
inline constexpr char no_nvidia_gpu[] = "A CUDA-capable NVIDIA GPU is required by this prototype.";
inline constexpr char gpu_unavailable[] = "No compatible graphics device is available.";
inline constexpr char monitor_interop[] =
    "No compatible NVIDIA device could open a GPU capture surface.";
inline constexpr char hybrid_capture[] = "Windows could not capture this display across graphics devices.";
inline constexpr char capture_unavailable[] = "Windows could not deliver a monitor frame.";
// Only a completed, unwound capture failure can keep the worker ready. A
// driver fault, stale topology or protocol failure still retires the worker.
[[nodiscard]] constexpr bool recoverable_capture(std::string_view text) noexcept
{
    return text == hybrid_capture || text == capture_unavailable;
}
inline constexpr char gpu_memory_low[] = "There is insufficient free GPU memory. Close a GPU-heavy app and Refresh.";
inline constexpr char gpu_headroom_low[] =
    "GPU memory headroom is too low. Models were released; no capture was started.";
inline constexpr char monitor_memory[] =
    "This enabled monitor does not fit the available GPU memory. No partial snapshot was published.";
inline constexpr char displays_changed[] = "The enabled displays changed. Refresh again.";
inline constexpr char display_configuration_changed[] = "The display configuration changed. Refresh again.";
inline constexpr char adapter_disappeared[] = "A monitor's graphics adapter disappeared.";
// engine.cpp throws these when an installed file is missing or changed.
inline constexpr char model_changed[] = "A pinned OCR model or dictionary changed; preparation is required.";
inline constexpr char runtime_unavailable[] = "The local TensorRT runtime or one of its dependencies is unavailable.";
inline constexpr char runtime_too_old[] = "TensorRT ABI 11, version 11.4.0.106 or newer is required.";
inline constexpr char preparation_unavailable[] = "Local TensorRT model-preparation components are unavailable.";
} // namespace worker_message

// A worker failure message names a cause only when it is one of the above.
[[nodiscard]] inline WorkflowFailure failure_from_worker_message(std::string_view text) noexcept
{
    using namespace worker_message;
    if (text == no_nvidia_gpu)
        return WorkflowFailure::nvidia_gpu;
    if (text == hybrid_capture)
        return WorkflowFailure::hybrid_capture;
    if (text == capture_unavailable)
        return WorkflowFailure::incomplete_capture;
    if (text == monitor_interop || text == gpu_unavailable)
        return WorkflowFailure::monitor_gpu;
    if (text == gpu_memory_low || text == gpu_headroom_low || text == monitor_memory)
        return WorkflowFailure::gpu_memory;
    if (text == displays_changed || text == display_configuration_changed || text == adapter_disappeared)
        return WorkflowFailure::display_changed;
    if (text == model_changed || text == runtime_unavailable || text == runtime_too_old ||
        text == preparation_unavailable)
        return WorkflowFailure::files;
    return WorkflowFailure::ocr_worker;
}
// How the worker process ended, when it ended without a message. The worker
// imports nvcuda.dll, which only the NVIDIA driver installs; the app itself
// imports the same runtime DLLs, so a missing DLL here is the driver's. An
// entry point missing from nvcuda.dll is a driver older than the worker.
inline constexpr std::uint32_t worker_exit_deadline = 124; // ProcessDeadline's termination code.
inline constexpr std::uint32_t worker_exit_gpu_fault = 3;  // gpu_runtime.hpp ends the worker after a GPU error.
inline constexpr std::uint32_t worker_exit_dll_not_found = 0xC0000135U;
inline constexpr std::uint32_t worker_exit_entry_point_not_found = 0xC0000139U;
[[nodiscard]] inline std::optional<WorkflowFailure> failure_from_worker_exit(std::uint32_t code) noexcept
{
    if (code == worker_exit_dll_not_found || code == worker_exit_entry_point_not_found)
        return WorkflowFailure::nvidia_gpu;
    if (code == worker_exit_deadline)
        return WorkflowFailure::timed_out;
    if (code == worker_exit_gpu_fault)
        return WorkflowFailure::gpu_fault;
    return std::nullopt;
}

// What happened, as the strip's first part ("State · next step").
[[nodiscard]] inline std::wstring_view failure_brief(WorkflowFailure failure) noexcept
{
    switch (failure)
    {
    case WorkflowFailure::invalid_result:
        return L"Read failed: result not usable";
    case WorkflowFailure::capture_exclusion:
        return L"Not read: OkuRead could not hide its own windows";
    case WorkflowFailure::incomplete_capture:
        return L"Not read: a monitor could not be captured";
    case WorkflowFailure::nvidia_gpu:
        return L"Not read: no working NVIDIA GPU";
    case WorkflowFailure::monitor_gpu:
        return L"Not read: graphics device unavailable";
    case WorkflowFailure::hybrid_capture:
        return L"Not read: capture between GPUs failed";
    case WorkflowFailure::gpu_memory:
        return L"Not read: not enough free GPU memory";
    case WorkflowFailure::display_changed:
        return L"Not read: the display changed";
    case WorkflowFailure::timed_out:
        return L"Read took too long";
    case WorkflowFailure::setup:
        return L"Setup did not finish";
    case WorkflowFailure::setup_cancelled:
        return L"Setup cancelled";
    case WorkflowFailure::files:
        return L"Not read: OkuRead files are missing or damaged";
    case WorkflowFailure::gpu_fault:
        return L"Not read: the GPU reported a problem";
    case WorkflowFailure::reader_lost:
        return L"OkuRead can no longer read";
    default:
        return L"Read failed";
    }
}
// Whether Refresh can help at all: not when files are damaged or the reading
// process is gone, so those lines never name it.
[[nodiscard]] constexpr bool refresh_can_help(WorkflowFailure failure) noexcept
{
    return failure != WorkflowFailure::files && failure != WorkflowFailure::reader_lost;
}
// The next step. Refresh alone cannot help when the GPU, its driver or a
// display driver is the cause, so the step names what can.
[[nodiscard]] inline std::wstring_view failure_step(WorkflowFailure failure) noexcept
{
    switch (failure)
    {
    case WorkflowFailure::nvidia_gpu:
        return L"install or update the NVIDIA driver, then Refresh";
    case WorkflowFailure::monitor_gpu:
        return L"check the graphics drivers, then Refresh";
    case WorkflowFailure::hybrid_capture:
        return L"check both graphics drivers, then Refresh";
    case WorkflowFailure::incomplete_capture:
        return L"check Windows capture access, then Refresh";
    case WorkflowFailure::gpu_memory:
        return L"close a GPU-heavy app, then Refresh";
    case WorkflowFailure::display_changed:
        return L"Refresh to read again";
    case WorkflowFailure::setup:
    case WorkflowFailure::setup_cancelled:
        return L"Refresh to continue";
    case WorkflowFailure::files:
        return L"repair OkuRead in Installed apps";
    case WorkflowFailure::reader_lost:
        return L"quit OkuRead and start it again";
    default:
        return L"Refresh to try again";
    }
}
// The one line for a failed read: the strip, the tray tip, speech and Read
// document all show it word for word.
[[nodiscard]] inline std::wstring failure_line(WorkflowFailure failure, bool earlier_text_kept)
{
    std::wstring line(failure_brief(failure));
    if (earlier_text_kept)
        line += L" · earlier text kept";
    line += L" · ";
    line += failure_step(failure);
    return line;
}
// Read document's title part after a failed read: the cause in the strip's own
// words, then whether earlier text was kept (Opus, UI round 6). A cancelled
// setup says "Setup cancelled, no earlier text", not "read failed".
[[nodiscard]] inline std::wstring failure_title(std::optional<WorkflowFailure> failure, bool earlier_text_kept)
{
    std::wstring title(failure_brief(failure.value_or(WorkflowFailure::ocr_worker)));
    title += earlier_text_kept ? L", earlier text kept" : L", no earlier text";
    return title;
}
// The full sentence (Qt shell and tests); speech uses failure_line().
[[nodiscard]] inline std::wstring_view failure_text(WorkflowFailure failure) noexcept
{
    switch (failure)
    {
    case WorkflowFailure::invalid_result:
        return L"The OCR result could not be accepted.";
    case WorkflowFailure::capture_exclusion:
        return L"Capture exclusion could not be verified, so OCR did not start.";
    case WorkflowFailure::incomplete_capture:
        return L"Not every enabled monitor could be read.";
    case WorkflowFailure::nvidia_gpu:
        return L"No working NVIDIA GPU was found. The NVIDIA driver may be missing or too old.";
    case WorkflowFailure::monitor_gpu:
        return L"OkuRead could not open a compatible graphics device for screen capture.";
    case WorkflowFailure::hybrid_capture:
        return L"Windows could not send this display to the NVIDIA GPU.";
    case WorkflowFailure::gpu_memory:
        return L"There was not enough free GPU memory.";
    case WorkflowFailure::display_changed:
        return L"The display changed while the screen was read.";
    case WorkflowFailure::timed_out:
        return L"The read took too long and was stopped.";
    case WorkflowFailure::setup:
        return L"One-time setup did not finish. Completed steps are kept.";
    case WorkflowFailure::setup_cancelled:
        return L"One-time setup was cancelled. Completed steps are kept.";
    case WorkflowFailure::files:
        return L"OkuRead files are missing or damaged.";
    case WorkflowFailure::gpu_fault:
        return L"The GPU reported a problem.";
    case WorkflowFailure::reader_lost:
        return L"OkuRead can no longer read the screen.";
    default:
        return L"The OCR worker stopped.";
    }
}
// Read document's header carries the failure in bits 6..9: 0 none, else kind+1.
inline constexpr unsigned document_failure_shift = 6, document_failure_mask = 15U << document_failure_shift;
static_assert(workflow_failure_count <= (document_failure_mask >> document_failure_shift));
[[nodiscard]] constexpr std::uint32_t document_failure_bits(std::optional<WorkflowFailure> failure) noexcept
{
    return failure ? (static_cast<std::uint32_t>(*failure) + 1U) << document_failure_shift : 0U;
}
[[nodiscard]] constexpr std::optional<WorkflowFailure> document_failure(std::uint32_t flags) noexcept
{
    const auto value = (flags & document_failure_mask) >> document_failure_shift;
    if (!value || value > workflow_failure_count)
        return std::nullopt;
    return static_cast<WorkflowFailure>(value - 1);
}
} // namespace okuread::prototype
