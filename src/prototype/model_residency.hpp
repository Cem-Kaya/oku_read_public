#pragma once
#include <chrono>
#include <cstdint>
#include <stdexcept>

namespace okuread::prototype {

// Policy only: the broker applies eviction off the UI thread after GPU drain.
// Both timers are measured from the last completed useful model operation.
// Retaining host model bytes never authorizes CPU OCR or background inference.
struct ModelRetention {
    std::chrono::milliseconds gpu{60000};
    std::chrono::milliseconds memory{900000};
    void validate() const {
        constexpr auto maximum=std::chrono::hours(24);
        if(gpu.count()<0 || memory.count()<0 || gpu>maximum || memory>maximum || memory<gpu)
            throw std::invalid_argument("Model memory retention must be at least the GPU retention and no more than 24 hours.");
    }
    bool operator==(const ModelRetention&) const = default;
};

class ModelResidency final {
public:
    using Clock=std::chrono::steady_clock;
    using Time=Clock::time_point;
    enum class Place { unloaded, system_memory, gpu };
    enum class Eviction { none, gpu, all };
    explicit ModelResidency(ModelRetention value={}):retention_(value){retention_.validate();}
    void configure(ModelRetention value){value.validate();retention_=value;}
    void automatic(bool value) noexcept{automatic_=value;}
    void begin() noexcept{busy_=true;}
    void completed(Time now,bool models_ready=true) noexcept {
        busy_=false;
        if(models_ready){last_use_=now;place_=Place::gpu;}
    }
    void failed() noexcept{busy_=false;}
    [[nodiscard]] Eviction due(Time now) const noexcept {
        if(busy_ || automatic_ || place_==Place::unloaded || now<last_use_)return Eviction::none;
        const auto idle=now-last_use_;
        // Expiring both timers requires one complete release, never a reload.
        if(idle>=retention_.memory)return Eviction::all;
        if(place_==Place::gpu && idle>=retention_.gpu)return Eviction::gpu;
        return Eviction::none;
    }
    void released_gpu() noexcept{if(place_==Place::gpu)place_=Place::system_memory;}
    void released_all() noexcept{place_=Place::unloaded;busy_=false;}
    [[nodiscard]] Place place() const noexcept{return place_;}
    [[nodiscard]] ModelRetention retention() const noexcept{return retention_;}
private:
    ModelRetention retention_;
    Place place_{Place::unloaded};
    Time last_use_{};
    bool busy_{},automatic_{};
};
} // namespace okuread::prototype
