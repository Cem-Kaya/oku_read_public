// Request-scoped GPU clock request. See clock_request.hpp and decision 0023.
#include "clock_request.hpp"
#include <windows.h>
#include <cuda.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

namespace okuread::prototype {
namespace {
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
std::mutex nvapi_lifecycle;
double since_ms(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
// NV_SET_SLEEP_MODE_PARAMS_V1 and the interface identifiers below are from the
// public NVAPI SDK (nvapi.h and nvapi_interface.h, MIT licence). The driver's
// own nvapi64.dll is used through its query interface; no NVAPI code or
// library is part of OkuRead.
struct SleepMode {
    std::uint32_t version;std::uint8_t low_latency,boost;std::uint32_t minimum_interval_us;
    std::uint8_t markers,minimum_queue_time;std::uint8_t reserved[30];
};
static_assert(sizeof(SleepMode)==44);
constexpr std::uint32_t sleep_mode_version=sizeof(SleepMode)|(1U<<16);
constexpr unsigned initialize_id=0x0150e828,unload_id=0xd22bdd7e,set_sleep_mode_id=0xac1ca9e0;
// Unavailable reasons, kept apart from NVAPI's own small negative codes.
enum Unavailable:int {disabled=-1000,no_library=-1001,no_query=-1002,no_function=-1003,no_cuda_luid=-1010,no_factory=-1011,no_adapter=-1012,no_device=-1013};
}

struct ClockRequest::Impl {
    const int device;const bool enabled;
    mutable std::mutex mutex;std::condition_variable changed;
    bool started{},stopping{},wanted{};Clock::time_point deadline{},not_before{};
    ClockRequestState numbers;
    std::thread thread;
    Impl(int cuda_device,bool on):device(cuda_device),enabled(on){if(!enabled)numbers.setup_status=disabled;}
    void start(){if(!started && numbers.setup_status>0){not_before=Clock::now()+std::chrono::milliseconds(quiet_ms);thread=std::thread([this]{run();});started=true;}} // mutex held

    struct Driver {
        HMODULE module{};int (*unload)(){};int (*set)(IUnknown*,SleepMode*){};ComPtr<ID3D11Device> d3d;
        ~Driver(){
            d3d.Reset();
            if(unload){std::lock_guard lock(nvapi_lifecycle);unload();}
            if(module)FreeLibrary(module);
        }
        int request(bool on) const {SleepMode mode{};mode.version=sleep_mode_version;mode.boost=on;return set(d3d.Get(),&mode);}
    };
    int prepare(Driver& driver) const {
        driver.module=LoadLibraryExW(L"nvapi64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!driver.module)return no_library;
        const auto query=reinterpret_cast<void*(*)(unsigned)>(GetProcAddress(driver.module,"nvapi_QueryInterface"));
        if(!query)return no_query;
        const auto initialize=reinterpret_cast<int(*)()>(query(initialize_id));
        const auto unload=reinterpret_cast<int(*)()>(query(unload_id));
        driver.set=reinterpret_cast<int(*)(IUnknown*,SleepMode*)>(query(set_sleep_mode_id));
        if(!initialize || !unload || !driver.set)return no_function;
        {
            std::lock_guard lock(nvapi_lifecycle);
            if(const int status=initialize())return status;
        }
        driver.unload=unload;
        // The private device lives on the adapter that owns this CUDA device.
        CUdevice handle{};char luid[8]{};unsigned mask{};
        if(cuInit(0)!=CUDA_SUCCESS || cuDeviceGet(&handle,device)!=CUDA_SUCCESS || cuDeviceGetLuid(luid,&mask,handle)!=CUDA_SUCCESS)return no_cuda_luid;
        ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))return no_factory;
        for(UINT index=0;;++index){
            ComPtr<IDXGIAdapter1> adapter;if(factory->EnumAdapters1(index,&adapter)==DXGI_ERROR_NOT_FOUND)return no_adapter;
            DXGI_ADAPTER_DESC1 description{};if(FAILED(adapter->GetDesc1(&description)) || std::memcmp(&description.AdapterLuid,luid,sizeof luid)!=0)continue;
            return SUCCEEDED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&driver.d3d,nullptr,nullptr))?0:no_device;
        }
    }
    void run(){
        Driver driver;std::unique_lock lock(mutex);
        // The private device is created while no read is in flight: once the quiet
        // time after prepare() has passed, or as soon as an analysis has ended. The
        // first D3D11 device of a process takes about 170 ms to create, and a read
        // that ran beside it was 5 to 15 ms slower (measured, speed council round 3).
        while(!stopping && (wanted || Clock::now()<not_before)){
            if(wanted && Clock::now()>=deadline){wanted=false;++numbers.expired;continue;}
            if(!wanted)deadline={};
            changed.wait_until(lock,wanted?deadline:not_before);
        }
        if(stopping)return;
        deadline={};numbers.setup_status=2;
        lock.unlock();const auto began=Clock::now();const int prepared=prepare(driver);lock.lock();
        numbers.setup_status=prepared;numbers.setup_ms=since_ms(began);
        for(;;){
            if(numbers.setup_status!=0)wanted=false;
            if(wanted && Clock::now()>=deadline){wanted=false;++numbers.expired;}
            const bool want=wanted && !stopping;
            if(numbers.setup_status==0 && want!=numbers.active){
                // About 3 ms at full clock and about 17 ms when the call raises the clock (measured medians),
                // so it runs unlocked.
                lock.unlock();const auto call=Clock::now();const int status=driver.request(want);const double took=since_ms(call);lock.lock();
                numbers.last_status=status;
                if(status!=0){
                    numbers.setup_status=status<0?status:-status;
                    // A refused withdrawal may leave boost enabled on this
                    // device. Retire it before reporting the request inactive.
                    lock.unlock();
                    driver.d3d.Reset();
                    lock.lock();
                    numbers.active=false;
                    continue;
                }
                numbers.active=want;
                if(want){++numbers.applied;numbers.last_on_ms=took;}else{++numbers.released;numbers.last_off_ms=took;}
                continue;
            }
            if(stopping)return;
            if(wanted)changed.wait_until(lock,deadline);
            else{deadline={};changed.wait(lock);}
        }
    }
};

ClockRequest::ClockRequest(int cuda_device,bool enabled):impl_(std::make_unique<Impl>(cuda_device,enabled)){}
ClockRequest::~ClockRequest(){
    {std::lock_guard lock(impl_->mutex);impl_->stopping=true;}
    impl_->changed.notify_all();if(impl_->thread.joinable())impl_->thread.join();
}
void ClockRequest::prepare() noexcept {
    if(!impl_->enabled)return;
    try{std::lock_guard lock(impl_->mutex);impl_->start();}catch(...){} // No helper thread: reads continue without a clock request.
}
bool ClockRequest::begin() noexcept {
    if(!impl_->enabled)return false;
    bool ready{};
    try{
        std::lock_guard lock(impl_->mutex);
        if(impl_->numbers.setup_status<0)return false;
        impl_->start();
        const auto now=Clock::now();
        if(impl_->deadline==Clock::time_point{})impl_->deadline=now+std::chrono::milliseconds(bound_ms);
        // Repeated hints cannot extend the lifetime of a live request.
        if(now>=impl_->deadline)return false;
        impl_->wanted=true;++impl_->numbers.requested;
        ready=impl_->numbers.setup_status==0;
    }catch(...){return false;}
    impl_->changed.notify_all();return ready;
}
void ClockRequest::end() noexcept {
    {
        // An analysis has ended, so no read is in flight: a pending preparation may start now.
        std::lock_guard lock(impl_->mutex);
        if(!impl_->wanted && impl_->not_before==Clock::time_point{})return;
        impl_->wanted=false;impl_->not_before={};
    }
    impl_->changed.notify_all();
}
ClockRequestState ClockRequest::state() const noexcept {std::lock_guard lock(impl_->mutex);return impl_->numbers;}
}
