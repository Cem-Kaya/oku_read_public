#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace okuread::native_app {
// Composition evidence for the broker's capture barrier.
//
// Every OkuRead window is created hidden and receives WDA_EXCLUDEFROMCAPTURE
// before it is first shown, so it never enters a capturable composed frame.
// A DwmFlush is therefore only needed after one of our windows may have been
// composed WITHOUT exclusion: screenshot-testing affinity, an exclusion
// transition, a system/tray menu (also the document process's system menu),
// the settings flyout and its drop-downs, or a screenshot-mode document. Each such source calls note() when it starts and
// again after it stops being capturable (hide, close or affinity restored),
// always before the next read is queued. The barrier skips the flush only when
// no note() happened since its last successful flush. The initial state is
// unflushed, so the first read of every process flushes.
class CaptureExposure {
public:
    // Numeric diagnostic only: which kind of source noted last.
    enum Source:unsigned {unknown,policy,policy_query,transition,menu,tray,settings_open,settings_affinity,settings_close,document_show,document_close,document_menu};
    void note(Source source=unknown) noexcept { last_.store(source);epoch_.fetch_add(1); }
    [[nodiscard]] std::uint64_t current() const noexcept { return epoch_.load(); }
    [[nodiscard]] unsigned last_source() const noexcept { return last_.load(); }
    // True when a flush that completed after `seen` was observed has already
    // composed every exposure up to and including `seen`.
    [[nodiscard]] bool composed(std::uint64_t seen) const noexcept { return flushed_.load()==seen; }
    // Call only after a successful DwmFlush that started after reading `seen`.
    void flushed(std::uint64_t seen) noexcept {
        auto previous=flushed_.load();
        while(previous<seen && !flushed_.compare_exchange_weak(previous,seen)){}
    }
private:
    std::atomic<std::uint64_t> epoch_{1},flushed_{0};std::atomic<unsigned> last_{unknown};
};
inline CaptureExposure& capture_exposure() noexcept { static CaptureExposure value; return value; }

// Composition backpressure off the request path. The per-read DwmFlush also
// kept publications from outrunning a slowly composing DWM (display off or a
// never-composed desktop): without it, 16 rapid 512-window publications left a
// later flush blocked for 30 s. After each publication the pacer flushes on its
// own thread. The next read's barrier waits (bounded) for it before capture and
// fails closed if it has not finished, so at most one publication is ever ahead
// of composition and capture/OCR never compete with DWM draining it.
//
// The pacer is backpressure only. It never certifies an exposure: a window
// teardown can still be in progress on the UI thread while this flush runs, so
// only the barrier's own flush, on the request path after the UI has queued
// the read, may mark exposures as composed.
class CompositionPacer {
public:
    explicit CompositionPacer(std::function<bool()> flush,std::chrono::milliseconds shutdown_bound=std::chrono::milliseconds(2000))
        :state_(std::make_shared<State>()),shutdown_bound_(shutdown_bound){
        state_->flush=std::move(flush);
        thread_=std::thread([state=state_]{run(*state);});
    }
    // DwmFlush cannot be cancelled. A flush still blocked after the bound is
    // left to finish on its own thread, which owns the shared state it touches.
    ~CompositionPacer(){
        std::unique_lock lock(state_->mutex);state_->stop=true;state_->changed.notify_all();
        const bool exited=state_->changed.wait_for(lock,shutdown_bound_,[&]{return state_->exited;});
        lock.unlock();
        if(exited)thread_.join();else thread_.detach();
    }
    CompositionPacer(const CompositionPacer&)=delete;CompositionPacer& operator=(const CompositionPacer&)=delete;
    void request() noexcept { {std::lock_guard lock(state_->mutex);state_->requested=true;} state_->changed.notify_all(); }
    // True when no flush is requested or running. Never waits past `bound`.
    // False means composition is still pending: the caller must not capture.
    [[nodiscard]] bool settle(std::chrono::milliseconds bound){
        std::unique_lock lock(state_->mutex);return state_->changed.wait_for(lock,bound,[&]{return !state_->requested && !state_->running;});
    }
    [[nodiscard]] std::uint64_t flushes() const noexcept { return state_->flushes.load(); }
private:
    struct State {
        std::function<bool()> flush;std::mutex mutex;std::condition_variable changed;
        bool requested{},running{},stop{},exited{};std::atomic<std::uint64_t> flushes{};
    };
    static void run(State& state) noexcept {
        std::unique_lock lock(state.mutex);
        for(;;){
            state.changed.wait(lock,[&]{return state.stop || state.requested;});
            if(state.stop)break;
            state.requested=false;state.running=true;lock.unlock();
            try{(void)state.flush();}catch(...){}
            state.flushes.fetch_add(1);
            lock.lock();state.running=false;state.changed.notify_all();
        }
        state.exited=true;state.changed.notify_all();
    }
    std::shared_ptr<State> state_;std::chrono::milliseconds shutdown_bound_;std::thread thread_;
};
} // namespace okuread::native_app
