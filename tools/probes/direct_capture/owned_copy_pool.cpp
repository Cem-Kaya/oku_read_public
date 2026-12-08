#include "owned_copy_pool.hpp"
#include "gpu_copy.hpp"
#include "sampler.hpp"
#include <cuda_d3d11_interop.h>
#include <okuread/analysis/color.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {
using Clock=std::chrono::steady_clock;
[[noreturn]] void quarantine(const char* operation,cudaError_t result=cudaErrorUnknown) {
    std::cerr << "{\"event\":\"owned_pool_quarantine\",\"operation\":\"" << operation
        << "\",\"cuda_error\":" << static_cast<int>(result) << "}\n" << std::flush;
    ExitProcess(3);
}
void checked(cudaError_t result,const char* operation) { if(result!=cudaSuccess)quarantine(operation,result); }
bool complete(cudaEvent_t event) {
    const auto result=cudaEventQuery(event);
    if(result==cudaErrorNotReady)return false;
    checked(result,"poll_completion");return true;
}
template<class Predicate> void until(Predicate predicate,const char* operation) {
    // Correctness-fixture parking only. Receipt intervals include this polling
    // delay/host scheduling; this is not the production low-latency wake path.
    const auto limit=Clock::now()+std::chrono::seconds(5);
    while(!predicate()) {
        if(Clock::now()>=limit)quarantine(operation);
        Sleep(1);
    }
}
bool equal(const ProbeSum& a,const ProbeSum& b) {
    return a.sum==b.sum && a.weighted==b.weighted && a.canonical_sum==b.canonical_sum && a.canonical_weighted==b.canonical_weighted;
}
ProbeSum joined(const ProbeSum* r) {
    ProbeSum total{};total.sum=r[0].sum+r[1].sum;total.weighted=r[0].weighted+r[1].weighted;
    total.canonical_sum=r[0].canonical_sum+r[1].canonical_sum;
    total.canonical_weighted=r[0].canonical_weighted+r[1].canonical_weighted;
    return total;
}
enum class Phase { free,copy_pending,copied,mapped,reading,numeric_pending,readers_complete,unmap_pending };
std::atomic<std::uint64_t> owner_sequence{1};
std::uint64_t next_owner() {
    const auto owner=owner_sequence.fetch_add(1);
    if(!owner || owner==std::numeric_limits<std::uint64_t>::max())quarantine("pool_identity_exhausted");
    return owner;
}
struct Ticket { size_t slot{};std::uint64_t serial{},epoch{},owner{}; };
// This observation does not replace a final scene/session/privacy authority
// check if publication is deferred after the receipt.
struct ReadReceipt { ProbeSum sum{};bool publishable{}; };

// Control-thread-owned prototype. Every slot has its own completion events;
// one stream's larger/faster completion cannot retire another slot or reader.
// Allocations, registration, streams, events and numeric buffers are prepared
// before admission. Ordinary warm reuse does not recreate them.
class OwnedPool {
    struct Slot {
        explicit Slot(ID3D11Device* device,const D3D11_TEXTURE2D_DESC& desc):copy(device) {
            copy.prepare(desc);
            checked(cudaGraphicsD3D11RegisterResource(&resource,copy.texture(),cudaGraphicsRegisterFlagsSurfaceLoadStore),"register_owned_slot");
            checked(cudaGraphicsResourceSetMapFlags(resource,cudaGraphicsMapFlagsReadOnly),"owned_slot_read_only");
            for(auto* stream:{&join,&first,&second})checked(cudaStreamCreateWithFlags(stream,cudaStreamNonBlocking),"create_slot_stream");
            for(auto* event:{&ready,&first_done,&second_done,&readers_done,&numeric_done,&unmapped})
                checked(cudaEventCreateWithFlags(event,cudaEventDisableTiming),"create_slot_event");
            checked(cudaMalloc(reinterpret_cast<void**>(&device_result),2*sizeof(ProbeSum)),"allocate_slot_numeric_device");
            checked(cudaHostAlloc(reinterpret_cast<void**>(&host_result),2*sizeof(ProbeSum),cudaHostAllocDefault),"allocate_slot_numeric_host");
        }
        ~Slot() {
            if(phase!=Phase::free)quarantine("destroy_slot_before_completion");
            checked(cudaGraphicsUnregisterResource(resource),"unregister_completed_owned_slot");
            checked(cudaFree(device_result),"free_slot_numeric_device");
            checked(cudaFreeHost(host_result),"free_slot_numeric_host");
            for(auto event:{ready,first_done,second_done,readers_done,numeric_done,unmapped})checked(cudaEventDestroy(event),"destroy_slot_event");
            for(auto stream:{join,first,second})checked(cudaStreamDestroy(stream),"destroy_slot_stream");
        }
        GpuCopyProbe copy;
        cudaGraphicsResource_t resource{};
        cudaStream_t join{},first{},second{};
        cudaEvent_t ready{},first_done{},second_done{},readers_done{},numeric_done{},unmapped{};
        cudaSurfaceObject_t surface{};
        ProbeSum *device_result{},*host_result{};
        Phase phase{Phase::free};
        std::uint64_t serial{},epoch{};
        bool cancelled{};
    };
public:
    static constexpr size_t capacity=3;
    explicit OwnedPool(ID3D11Device* device,std::uint64_t byteLimit):byte_limit_(byteLimit),owner_(next_owner()) { device_.copy_from(device); }
    ~OwnedPool() { drain(); }
    OwnedPool(const OwnedPool&)=delete;
    OwnedPool& operator=(const OwnedPool&)=delete;
    bool configure(UINT width,UINT height,DXGI_FORMAT format) {
        if(!retiring_ || active())return false;
        const std::uint64_t channels=format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:format==DXGI_FORMAT_R16G16B16A16_FLOAT?8U:0U;
        if(!width || !height || !channels || static_cast<std::uint64_t>(width)*height>byte_limit_/(capacity*channels))return false;
        // Release the old generation before allocating its replacement, so a
        // topology/format change does not temporarily double this image budget.
        for(auto& slot:slots_)slot.reset();
        desc_={};desc_.Width=width;desc_.Height=height;desc_.Format=format;desc_.MipLevels=1;desc_.ArraySize=1;
        desc_.SampleDesc.Count=1;desc_.Usage=D3D11_USAGE_DEFAULT;desc_.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        for(auto& slot:slots_) { slot=std::make_unique<Slot>(device_.get(),desc_);++registrations_; }
        if(epoch_==std::numeric_limits<std::uint64_t>::max())throw std::overflow_error("Pool epoch exhausted.");
        ++epoch_;retiring_=false;return true;
    }
    [[nodiscard]] std::optional<Ticket> try_copy(ID3D11Texture2D* source) {
        if(retiring_)return std::nullopt;
        D3D11_TEXTURE2D_DESC sourceDesc{};source->GetDesc(&sourceDesc);
        if(sourceDesc.Width!=desc_.Width || sourceDesc.Height!=desc_.Height || sourceDesc.Format!=desc_.Format)
            throw std::invalid_argument("Source shape/format requires an explicitly drained pool generation.");
        if(serial_==std::numeric_limits<std::uint64_t>::max())throw std::overflow_error("Pool ticket exhausted.");
        for(size_t i=0;i<capacity;++i)if(slots_[i]->phase==Phase::free) {
            auto& s=*slots_[i];s.copy.submit(source);s.phase=Phase::copy_pending;
            s.cancelled=false;s.serial=++serial_;s.epoch=epoch_;
            return Ticket{i,s.serial,s.epoch,owner_};
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<GpuCopyTiming> poll_copy(Ticket ticket) {
        auto& s=slot(ticket);require(s,Phase::copy_pending);
        auto receipt=s.copy.poll();if(receipt)s.phase=Phase::copied;
        return receipt;
    }
    void discard_copy(Ticket ticket) { auto& s=slot(ticket);require(s,Phase::copied);s.phase=Phase::free; }
    void map(Ticket ticket) {
        auto& s=slot(ticket);require(s,Phase::copied);
        if(s.cancelled || retiring_)throw std::logic_error("Cancelled image cannot start readers.");
        checked(cudaGraphicsMapResources(1,&s.resource,s.join),"map_owned_slot");
        cudaArray_t array{};checked(cudaGraphicsSubResourceGetMappedArray(&array,s.resource,0,0),"owned_slot_array");
        cudaResourceDesc view{};view.resType=cudaResourceTypeArray;view.res.array.array=array;
        checked(cudaCreateSurfaceObject(&s.surface,&view),"owned_slot_surface");
        s.host_result[0]=ProbeSum{};s.host_result[1]=ProbeSum{};
        checked(cudaMemcpyAsync(s.device_result,s.host_result,2*sizeof(ProbeSum),cudaMemcpyHostToDevice,s.join),"initialize_slot_numeric");
        checked(cudaEventRecord(s.ready,s.join),"owned_slot_map_ready");s.phase=Phase::mapped;
    }
    void launch(Ticket ticket,bool delayFirst=false) {
        auto& s=slot(ticket);require(s,Phase::mapped);
        if(s.cancelled || retiring_)throw std::logic_error("Cancelled image cannot submit readers.");
        checked(cudaStreamWaitEvent(s.first,s.ready,0),"slot_reader_1_ready");
        checked(cudaStreamWaitEvent(s.second,s.ready,0),"slot_reader_2_ready");
        const bool fp16=desc_.Format==DXGI_FORMAT_R16G16B16A16_FLOAT;
        checked(sample_capture_array(s.surface,static_cast<int>(desc_.Width),static_cast<int>(desc_.Height),fp16,0,delayFirst,s.device_result,s.first),"slot_reader_1");
        checked(sample_capture_array(s.surface,static_cast<int>(desc_.Width),static_cast<int>(desc_.Height),fp16,1,false,s.device_result+1,s.second),"slot_reader_2");
        checked(cudaEventRecord(s.first_done,s.first),"slot_reader_1_done");
        checked(cudaEventRecord(s.second_done,s.second),"slot_reader_2_done");
        // Reader set closes at launch. There is no API for adding a late reader.
        checked(cudaStreamWaitEvent(s.join,s.first_done,0),"slot_join_reader_1");
        checked(cudaStreamWaitEvent(s.join,s.second_done,0),"slot_join_reader_2");
        checked(cudaEventRecord(s.readers_done,s.join),"slot_join_receipt");s.phase=Phase::reading;
    }
    bool reader_complete(Ticket ticket,bool first) {
        auto& s=slot(ticket);require(s,Phase::reading);return complete(first?s.first_done:s.second_done);
    }
    [[nodiscard]] std::optional<ReadReceipt> poll_readers(Ticket ticket) {
        auto& s=slot(ticket);
        if(s.phase==Phase::reading) {
            if(!complete(s.readers_done))return std::nullopt;
            // A small D2H call is issued only after both readers complete;
            // host submission is never used as a reader-completion receipt.
            checked(cudaMemcpyAsync(s.host_result,s.device_result,2*sizeof(ProbeSum),cudaMemcpyDeviceToHost,s.join),"slot_numeric_readback");
            checked(cudaEventRecord(s.numeric_done,s.join),"slot_numeric_receipt");s.phase=Phase::numeric_pending;
        }
        require(s,Phase::numeric_pending);
        if(!complete(s.numeric_done))return std::nullopt;
        s.phase=Phase::readers_complete;return ReadReceipt{joined(s.host_result),!s.cancelled && !retiring_};
    }
    void unmap(Ticket ticket) {
        auto& s=slot(ticket);
        if(s.phase!=Phase::readers_complete && !(s.phase==Phase::mapped && s.cancelled))
            throw std::logic_error("Cannot release a slot before its closed reader set completes.");
        checked(cudaDestroySurfaceObject(s.surface),"destroy_completed_slot_surface");s.surface=0;
        checked(cudaGraphicsUnmapResources(1,&s.resource,s.join),"unmap_owned_slot");
        checked(cudaEventRecord(s.unmapped,s.join),"slot_unmap_receipt");s.phase=Phase::unmap_pending;
    }
    bool poll_released(Ticket ticket) {
        auto& s=slot(ticket);require(s,Phase::unmap_pending);
        if(!complete(s.unmapped))return false;
        s.phase=Phase::free;return true;
    }
    void cancel(Ticket ticket) { slot(ticket).cancelled=true; }
    void retire() noexcept { retiring_=true;for(auto& s:slots_)if(s)s->cancelled=true; }
    [[nodiscard]] size_t active() const noexcept {
        return static_cast<size_t>(std::count_if(slots_.begin(),slots_.end(),[](const auto& s) { return s && s->phase!=Phase::free; }));
    }
    [[nodiscard]] std::uint64_t logical_bytes() const noexcept {
        return static_cast<std::uint64_t>(desc_.Width)*desc_.Height*(desc_.Format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U)*capacity;
    }
    [[nodiscard]] size_t registrations() const noexcept { return registrations_; }
    void drain() {
        retire();
        until([&] {
            for(size_t i=0;i<capacity;++i) {
                auto* s=slots_[i].get();if(!s || s->phase==Phase::free)continue;
                const Ticket ticket{i,s->serial,s->epoch,owner_};
                if(s->phase==Phase::copy_pending)(void)poll_copy(ticket);
                if(s->phase==Phase::copied)discard_copy(ticket);
                if(s->phase==Phase::reading || s->phase==Phase::numeric_pending)(void)poll_readers(ticket);
                if(s->phase==Phase::readers_complete || s->phase==Phase::mapped)unmap(ticket);
                if(s->phase==Phase::unmap_pending)(void)poll_released(ticket);
            }
            return active()==0;
        },"drain_timeout");
    }
private:
    Slot& slot(Ticket ticket) {
        if(ticket.owner!=owner_ || ticket.slot>=capacity || !slots_[ticket.slot] || slots_[ticket.slot]->phase==Phase::free ||
            slots_[ticket.slot]->serial!=ticket.serial || slots_[ticket.slot]->epoch!=ticket.epoch)
            throw std::logic_error("Stale or foreign owned-image ticket.");
        return *slots_[ticket.slot];
    }
    static void require(const Slot& s,Phase expected) { if(s.phase!=expected)throw std::logic_error("Invalid owned-image phase."); }
    winrt::com_ptr<ID3D11Device> device_;
    std::array<std::unique_ptr<Slot>,capacity> slots_;
    D3D11_TEXTURE2D_DESC desc_{};
    std::uint64_t byte_limit_{},epoch_{},serial_{};
    const std::uint64_t owner_{};
    size_t registrations_{};
    bool retiring_{true};
};

struct Fixture {
    winrt::com_ptr<ID3D11Texture2D> texture;
    ProbeSum reference{};
};
Fixture fixture(ID3D11Device* device,UINT width,UINT height,DXGI_FORMAT format,unsigned generation) {
    const UINT bytes=format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U;
    const auto count=static_cast<size_t>(width)*height;
    std::vector<std::uint16_t> data(count*bytes/2U);auto* raw=reinterpret_cast<std::uint8_t*>(data.data());
    Fixture result;
    for(size_t i=0;i<count;++i) {
        unsigned long long value=0;
        for(size_t c=0;c<4;++c) {
            const auto code=static_cast<unsigned>((i*37U+c*29U+generation*71U)%256U);
            const auto component=bytes==4U?(c==3?255U:code):(c==3?0x3c00U:0x3000U+code);
            if(bytes==4U)raw[i*4+c]=static_cast<std::uint8_t>(component);
            else data[i*4+c]=static_cast<std::uint16_t>(component);
            value+=component*(2ULL*c+1ULL);
        }
        result.reference.sum+=value;result.reference.weighted+=value*(i+1);
        okuread::color::Bgra canonical;
        if(bytes==4U)canonical=okuread::color::canonical_bgra8({raw[i*4],raw[i*4+1],raw[i*4+2],raw[i*4+3]},{});
        else {
            auto linear=[&](size_t c) { return std::bit_cast<float>((static_cast<std::uint32_t>(data[i*4+c])<<13)+0x38000000U); };
            canonical=okuread::color::canonical_scrgb({linear(0),linear(1),linear(2),linear(3)},{});
        }
        const auto cv=static_cast<unsigned long long>(canonical.b)+3ULL*canonical.g+5ULL*canonical.r+7ULL*canonical.a;
        result.reference.canonical_sum+=cv;result.reference.canonical_weighted+=cv*(i+1);
    }
    D3D11_TEXTURE2D_DESC desc{};desc.Width=width;desc.Height=height;desc.Format=format;desc.MipLevels=1;desc.ArraySize=1;
    desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data.data();initial.SysMemPitch=width*bytes;
    winrt::check_hresult(device->CreateTexture2D(&desc,&initial,result.texture.put()));return result;
}
Ticket admit(OwnedPool& pool,ID3D11Texture2D* source) {
    auto ticket=pool.try_copy(source);if(!ticket)throw std::runtime_error("Expected an available owned-image slot.");return *ticket;
}
GpuCopyTiming await_copy(OwnedPool& pool,Ticket ticket) {
    std::optional<GpuCopyTiming> receipt;
    until([&] { receipt=pool.poll_copy(ticket);return receipt.has_value(); },"fixture_copy_timeout");return *receipt;
}
ReadReceipt await_readers(OwnedPool& pool,Ticket ticket) {
    std::optional<ReadReceipt> receipt;
    until([&] { receipt=pool.poll_readers(ticket);return receipt.has_value(); },"fixture_reader_timeout");return *receipt;
}
void release(OwnedPool& pool,Ticket ticket) { pool.unmap(ticket);until([&] { return pool.poll_released(ticket); },"fixture_unmap_timeout"); }
template<class Action> bool rejected(Action action) {
    try { action(); } catch(const std::logic_error&) { return true; }return false;
}
} // namespace

bool owned_copy_pool_probe(ID3D11Device* device) {
    // Synthetic images only. The cap covers image bytes, not driver metadata,
    // registration or contexts; it is not an actual-VRAM measurement.
    constexpr std::uint64_t byteLimit=3ULL*960*544*8;
    OwnedPool pool(device,byteLimit);bool passed=true;
    {
        auto source=fixture(device,257,131,DXGI_FORMAT_B8G8R8A8_UNORM,5);
        GpuCopyProbe copy(device);copy.submit(source.texture.get());
        D3D11_TEXTURE2D_DESC desc{};source.texture->GetDesc(&desc);
        const bool guarded=copy.pending() && rejected([&] { copy.prepare(desc); }) && rejected([&] { copy.submit(source.texture.get()); });
        const auto receipt=copy.wait();
        const bool once=!copy.pending() && rejected([&] { (void)copy.poll(); });
        passed=guarded && once && receipt.timestamp_valid && passed;
        std::cout << "{\"event\":\"copy_pending_guards\",\"pending_overwrite_rejected\":" << (guarded?"true":"false")
            << ",\"duplicate_receipt_rejected\":" << (once?"true":"false") << "}\n" << std::flush;
    }
    for(const auto format:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT}) {
        for(const auto dimensions:{std::pair{257U,131U},std::pair{131U,257U},std::pair{960U,544U}}) {
            pool.retire();passed=pool.configure(dimensions.first,dimensions.second,format) && passed;
            const auto registrations=pool.registrations();
            std::array<Fixture,3> sources;
            for(unsigned i=0;i<sources.size();++i)sources[i]=fixture(device,dimensions.first,dimensions.second,format,i+1);
            std::array<Ticket,3> tickets;
            for(size_t i=0;i<tickets.size();++i)tickets[i]=admit(pool,sources[i].texture.get());
            const bool full=pool.active()==OwnedPool::capacity && !pool.try_copy(sources[0].texture.get());
            bool shapeBlocked=!pool.configure(1,1,format);
            passed=full && shapeBlocked && pool.logical_bytes()<=byteLimit && passed;
            for(auto ticket:tickets)passed=await_copy(pool,ticket).timestamp_valid && passed;
            // Returning/reusing a source after its copy receipt cannot change
            // the app-owned snapshots. This is a generated source, not WGC.
            winrt::com_ptr<ID3D11DeviceContext> context;device->GetImmediateContext(context.put());
            context->CopyResource(sources[0].texture.get(),sources[1].texture.get());context->Flush();
            for(auto ticket:tickets)pool.map(ticket);
            pool.launch(tickets[0],true);pool.launch(tickets[1]);pool.launch(tickets[2]);
            pool.cancel(tickets[1]);
            const bool earlyUnmapBlocked=rejected([&] { pool.unmap(tickets[0]); });
            until([&] { return pool.reader_complete(tickets[0],false); },"fixture_fast_reader_timeout");
            const bool slowPending=!pool.reader_complete(tickets[0],true);
            const auto second=await_readers(pool,tickets[1]);const auto third=await_readers(pool,tickets[2]);
            const bool outOfOrder=slowPending && !pool.reader_complete(tickets[0],true);
            const bool stillFull=!pool.try_copy(sources[2].texture.get());
            const auto first=await_readers(pool,tickets[0]);
            const bool pixels=equal(first.sum,sources[0].reference) && equal(second.sum,sources[1].reference) && equal(third.sum,sources[2].reference);
            const bool authority=first.publishable && !second.publishable && third.publishable;
            for(auto ticket:tickets)release(pool,ticket);
            const bool staleRejected=rejected([&] { pool.cancel(tickets[0]); });
            sources[0].reference=sources[1].reference;
            // Warm slot reuse must preserve registrations and wait for the
            // previous unmap receipt, not merely a reader's completion event.
            bool reuse=true;
            for(unsigned repeat=0;repeat<12;++repeat) {
                const auto index=(repeat+1)%sources.size();auto ticket=admit(pool,sources[index].texture.get());
                const auto copy=await_copy(pool,ticket);
                reuse=reuse && copy.timestamp_valid && copy.allocation_ms==0 && ticket.serial!=tickets[0].serial;
                pool.map(ticket);pool.launch(ticket);const auto result=await_readers(pool,ticket);
                reuse=reuse && result.publishable && equal(result.sum,sources[index].reference);release(pool,ticket);
            }
            const auto cancelled=admit(pool,sources[1].texture.get());pool.cancel(cancelled);
            (void)await_copy(pool,cancelled);
            const bool cancelledMapBlocked=rejected([&] { pool.map(cancelled); });pool.discard_copy(cancelled);
            // Retirement revokes authority immediately, but resources remain
            // protected until both readers and unmap finish during drain.
            const auto retired=admit(pool,sources[2].texture.get());(void)await_copy(pool,retired);
            pool.map(retired);pool.launch(retired);pool.retire();
            const bool retirementStopsAdmission=!pool.try_copy(sources[2].texture.get());
            shapeBlocked=shapeBlocked && !pool.configure(1,1,format);
            auto foreign=retired;++foreign.owner;
            const bool foreignRejected=rejected([&] { pool.cancel(foreign); });
            const auto retiredResult=await_readers(pool,retired);
            const bool revoked=!retiredResult.publishable && equal(retiredResult.sum,sources[2].reference);
            pool.drain();
            const bool bounded=pool.active()==0 && pool.registrations()==registrations && pool.logical_bytes()<=byteLimit;
            const bool rejectedOversize=!pool.configure(30720,30720,format);
            const bool condition=full && shapeBlocked && pixels && authority && earlyUnmapBlocked && stillFull && staleRejected && foreignRejected &&
                reuse && cancelledMapBlocked && retirementStopsAdmission && revoked && bounded && rejectedOversize;
            passed=condition && passed;
            std::cout << "{\"event\":\"owned_pool_fixture\",\"width\":" << dimensions.first << ",\"height\":" << dimensions.second
                << ",\"format\":" << format << ",\"slots\":3,\"owned_image_logical_bytes\":" << pool.logical_bytes()
                << ",\"warm_reuses\":12,\"warm_registration_count\":0,\"source_reused_after_copy\":true"
                << ",\"out_of_order_observed\":" << (outOfOrder?"true":"false") << ",\"forced_reader_gate_qualified\":false"
                << ",\"reference_equal\":" << (pixels?"true":"false") << ",\"cancel_and_retire_safe\":" << (authority && cancelledMapBlocked && revoked?"true":"false")
                << ",\"cpu_image_bytes\":0,\"metadata_readback_bytes_per_image\":" << 2*sizeof(ProbeSum)
                << ",\"passed\":" << (condition?"true":"false") << "}\n" << std::flush;
        }
    }
    // Destruction itself drains an in-flight copied image; no pool generation
    // is retired by an arbitrary delay or a highest-fence shortcut.
    {
        OwnedPool teardown(device,byteLimit);passed=teardown.configure(257,131,DXGI_FORMAT_B8G8R8A8_UNORM) && passed;
        auto source=fixture(device,257,131,DXGI_FORMAT_B8G8R8A8_UNORM,8);
        auto ticket=admit(teardown,source.texture.get());(void)await_copy(teardown,ticket);teardown.map(ticket);teardown.launch(ticket);
    }
    std::cout << "{\"event\":\"owned_pool_result\",\"passed\":" << (passed?"true":"false")
        << ",\"actual_wgc_pool_qualified\":false,\"hardware_copy_compute_overlap_claim\":false,\"device_loss_qualified\":false"
        << ",\"receipt_timing_includes_fixture_polling\":true}\n" << std::flush;
    return passed;
}
