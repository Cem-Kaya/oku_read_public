#pragma once
#include "process.hpp"
#include "snapshot_wire.hpp"
#include "protocol.hpp"
#include "process_deadline.hpp"
#include "model_residency.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <functional>

namespace okuread::native_app {
inline constexpr UINT backend_availability_message=WM_APP+170;
inline constexpr UINT model_preload_message=WM_APP+142;
inline constexpr UINT model_residency_message=WM_APP+149;
inline constexpr UINT model_preparation_message=WM_APP+157;
// A first read that prepares models is stopped after this long. Each finished
// model is saved, so the next read continues from there.
inline constexpr std::chrono::milliseconds maximum_preparation=std::chrono::minutes(40);
struct PreparationUpdate {RequestToken token;prototype::PreparationProgress progress;};
// GPU/decoder I/O and deadlines never run on a window/provider thread.
class Broker final {
    struct Request{RequestToken token;std::uint64_t epoch{};std::chrono::steady_clock::time_point queued;};
    HWND owner_{};std::filesystem::path directory_;std::wstring fixture_;
    unsigned budget_{};std::chrono::milliseconds request_budget_;
    std::chrono::milliseconds preparation_budget_;
    std::atomic_bool stopping_{},keep_{true};bool preload_{};std::atomic<std::uint64_t> epoch_{},residency_revision_{};
    std::atomic<std::int64_t> gpu_idle_ms_{60000},memory_idle_ms_{900000};
    std::atomic_bool automatic_{},extra_models_{true};
    std::mutex mutex_;std::condition_variable wake_;std::optional<Request> pending_;std::optional<RequestToken> test_hint_;
    bool hint_allowed_{};std::uint64_t hint_revision_{};
    std::deque<reading_fixture::RefreshUpdate> results_;
    std::optional<PreparationUpdate> preparation_;
    prototype::ProcessDeadline deadline_;
    std::function<bool()> before_read_;
    std::function<bool()> composition_barrier_;
    std::atomic<unsigned> preferred_{},available_{}; // Zero while probing. Auto is always available afterwards.
    std::thread thread_,probe_thread_;
    void probe_workers() noexcept;
    void run() noexcept;
    void post(reading_fixture::RefreshUpdate value);
    void post_preparation(PreparationUpdate value);
public:
    Broker(HWND owner,std::filesystem::path directory,std::wstring fixture={},unsigned budget=1536,
           std::chrono::milliseconds request_budget=std::chrono::milliseconds(120000),std::function<bool()> before_read={},
           bool keep_models=true,bool preload=false,std::function<bool()> composition_barrier={},prototype::ModelRetention retention={},
           std::chrono::milliseconds preparation_budget=maximum_preparation,bool extra_models=true,unsigned preferred_backend=0);
    unsigned available_backends() const noexcept { return available_.load(); }
    void prefer_backend(unsigned value) noexcept {
        if (fixture_.empty() && preferred_.exchange(value)!=value) ++residency_revision_;
        wake_.notify_all();
    }
    ~Broker();
    Broker(const Broker&)=delete;Broker& operator=(const Broker&)=delete;
    void read(RequestToken token,HWND source);
    void cancel() noexcept{++epoch_;{std::lock_guard lock(mutex_);test_hint_.reset();}wake_.notify_all();}
    void scheduled_hint();
    void automatic_hint_allowed(bool allowed){
        {std::lock_guard lock(mutex_);if(hint_allowed_!=allowed){hint_allowed_=allowed;++hint_revision_;test_hint_.reset();}}
        wake_.notify_all();
    }
    void residency(bool keep) noexcept{if(keep_.exchange(keep)!=keep)++residency_revision_;wake_.notify_all();}
    void extra_models(bool enabled) noexcept{if(extra_models_.exchange(enabled)!=enabled)++residency_revision_;wake_.notify_all();}
    void retention(prototype::ModelRetention value,bool automatic){
        value.validate();
        {std::lock_guard lock(mutex_);gpu_idle_ms_=value.gpu.count();memory_idle_ms_=value.memory.count();automatic_=automatic;++residency_revision_;}
        wake_.notify_all();
    }
    std::optional<reading_fixture::RefreshUpdate> take();
    std::optional<PreparationUpdate> take_preparation();
};
} // namespace okuread::native_app
