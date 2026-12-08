#pragma once
#include <memory>

namespace okuread::prototype {
// Numbers for private traces and tests. setup_status: 1 not started or waiting
// for a moment without a read, 2 creating the private device, 0 ready, negative
// unavailable (no NVIDIA interface, no matching adapter, refused by the driver,
// or switched off by a private test flag).
struct ClockRequestState {
    int setup_status{1},last_status{};
    double setup_ms{},last_on_ms{},last_off_ms{};
    unsigned requested{},applied{},released{},expired{};
    bool active{};
};
// Request-scoped GPU clock request for one CUDA device.
//
// After a few seconds without work the GPU runs at its idle clock, and load
// alone takes 140 to 350 ms to raise it (measured, RTX 4090). The driver's
// public NVAPI call NvAPI_D3D_SetSleepMode has a field, bLowLatencyBoost, that
// asks for full clocks regardless of load. begin() sets it on a private D3D11
// device of this process and end() clears it. The request also ends by itself
// at the `bound_ms` watchdog, subject to an in-flight driver call and driver
// cleanup. Hints cannot renew a live request. Nothing is persisted:
// no driver profile, registry value or setting outside this process changes,
// and the request ends with the device.
//
// All driver calls run on one helper thread, started by prepare() or by the
// first begin(). begin() and end() only post to it and never wait, so a
// request adds no time to a read. begin() returns true when the interface was
// ready and the request was posted; the caller then needs no other remedy.
// When the interface is unavailable every call does nothing.
//
// One request serves one CUDA device for the life of the process, so it
// survives the release of the models. The helper creates the private device
// only while no read is in flight: quiet_ms after prepare(), or when the
// analysis of a read that arrived earlier has ended.
class ClockRequest {
public:
    static constexpr unsigned bound_ms=1000,quiet_ms=250;
    ClockRequest(int cuda_device,bool enabled);~ClockRequest();
    ClockRequest(const ClockRequest&)=delete;ClockRequest& operator=(const ClockRequest&)=delete;
    void prepare() noexcept;
    [[nodiscard]] bool begin() noexcept;
    void end() noexcept;
    [[nodiscard]] ClockRequestState state() const noexcept;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
