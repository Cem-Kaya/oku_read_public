#include "owned_frame.hpp"
#include "gpu_copy.hpp"
#include <cuda_d3d11_interop.h>
#include <algorithm>
#include <cmath>

namespace okuread::prototype {
namespace {
struct DeviceScope {
    int previous{};bool changed{};
    explicit DeviceScope(int device) {
        check(cudaGetDevice(&previous),"owned_image_current_device");changed=previous!=device;
        if(changed)check(cudaSetDevice(device),"owned_image_select_device");
    }
    ~DeviceScope(){if(changed)check(cudaSetDevice(previous),"owned_image_restore_device");}
};
}
struct OwnedFrameStorage {
    winrt::com_ptr<ID3D11Texture2D> texture;
    cudaGraphicsResource_t resource{};int device{},width{},height{};DXGI_FORMAT format{};bool leased{};
    OwnedFrameStorage(winrt::com_ptr<ID3D11Texture2D> image,int cuda_device):texture(std::move(image)),device(cuda_device) {
        D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
        width=static_cast<int>(desc.Width);height=static_cast<int>(desc.Height);format=desc.Format;
        DeviceScope selected(device);
        check(cudaGraphicsD3D11RegisterResource(&resource,texture.get(),cudaGraphicsRegisterFlagsSurfaceLoadStore),"register_owned_frame");
    }
    ~OwnedFrameStorage() {
        if(leased)gpu_fault(static_cast<int>(cudaErrorNotReady),"unregister_leased_owned_frame");
        DeviceScope selected(device);
        check(cudaGraphicsUnregisterResource(resource),"unregister_completed_owned_frame");
    }
    [[nodiscard]] std::uint64_t bytes() const noexcept {
        return std::uint64_t(width)*height*(format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U);
    }
};
namespace {
std::shared_ptr<OwnedFrameStorage> registered(winrt::com_ptr<ID3D11Texture2D> texture) {
    int device{};check(cudaGetDevice(&device),"owned_frame_device");
    return std::make_shared<OwnedFrameStorage>(std::move(texture),device);
}
}
OwnedFrame::OwnedFrame(winrt::com_ptr<ID3D11Texture2D> texture,cudaStream_t stream,bool hdr,float white):
    OwnedFrame(registered(std::move(texture)),stream,hdr,white) { }
OwnedFrame::OwnedFrame(std::shared_ptr<OwnedFrameStorage> storage,cudaStream_t stream,bool hdr,float white):
    storage_(std::move(storage)),stream_(stream),hdr_(hdr),white_(white) {
    if(storage_->leased)throw std::logic_error("An owned image already has a reader lease.");
    if(hdr_!=(storage_->format==DXGI_FORMAT_R16G16B16A16_FLOAT) || !std::isfinite(white_) || white_<=0 || white_>10000)
        throw std::invalid_argument("Owned image color metadata does not match its format.");
    DeviceScope selected(storage_->device);storage_->leased=true;
    check(cudaGraphicsMapResources(1,&storage_->resource,stream_),"map_owned_frame");
    cudaArray_t array{};check(cudaGraphicsSubResourceGetMappedArray(&array,storage_->resource,0,0),"owned_frame_array");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    check(cudaCreateSurfaceObject(&surface_,&resource),"owned_frame_surface");
}
OwnedFrame::~OwnedFrame() {
    DeviceScope selected(storage_->device);
    // The reader set is closed before destruction. Do not advertise the slot
    // as reusable until both readers and this unmap have completed.
    check(cudaStreamSynchronize(stream_),"owned_frame_readers_complete");
    check(cudaDestroySurfaceObject(surface_),"release_owned_surface");
    check(cudaGraphicsUnmapResources(1,&storage_->resource,stream_),"unmap_owned_frame");
    check(cudaStreamSynchronize(stream_),"owned_unmap_complete");storage_->leased=false;
}
gpu::Image OwnedFrame::view() const { return {surface_,storage_->width,storage_->height,hdr_?1:0,white_,nullptr,0}; }

struct OwnedCopySlot::Impl {
    winrt::com_ptr<ID3D11Device> device;
    int cuda_device{};std::uint64_t byte_limit{},registration_count{},observed_bytes{};
    std::unique_ptr<GpuCopyProbe> copy;
    std::shared_ptr<OwnedFrameStorage> storage;
    GpuCopyTiming receipt{};bool copied{};
    Impl(ID3D11Device* d3d,int cuda,std::uint64_t limit):cuda_device(cuda),byte_limit(limit) {
        device.copy_from(d3d);
        if(!d3d || !byte_limit)throw std::invalid_argument("An owned copy slot needs a device and explicit image budget.");
    }
};
OwnedCopySlot::OwnedCopySlot(ID3D11Device* device,int cuda_device,std::uint64_t byte_limit):
    impl_(std::make_unique<Impl>(device,cuda_device,byte_limit)) { }
OwnedCopySlot::~OwnedCopySlot()=default;
bool OwnedCopySlot::available() const noexcept { return !impl_->copied && (!impl_->storage || !impl_->storage->leased); }
std::uint64_t OwnedCopySlot::logical_bytes() const noexcept { return impl_->storage?impl_->storage->bytes():0; }
std::uint64_t OwnedCopySlot::observed_resident_bytes() const noexcept { return impl_->storage?impl_->observed_bytes:0; }
std::uint64_t OwnedCopySlot::registrations() const noexcept { return impl_->registration_count; }
void OwnedCopySlot::copy(ID3D11Texture2D* source) {
    if(!available())throw std::logic_error("An owned slot is still copied or leased to readers.");
    if(!source)throw std::invalid_argument("Missing owned-copy source.");
    D3D11_TEXTURE2D_DESC desc{};source->GetDesc(&desc);
    const unsigned channels=desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT?8U:0U;
    if(!channels || !desc.Width || !desc.Height || desc.Width>30720 || desc.Height>30720 ||
       desc.SampleDesc.Count!=1 || desc.MipLevels!=1 || desc.ArraySize!=1 ||
       std::uint64_t(desc.Width)*desc.Height>impl_->byte_limit/channels)
        throw std::invalid_argument("Owned-copy source exceeds the slot's size, format or image budget.");
    winrt::com_ptr<ID3D11Device> owner;source->GetDevice(owner.put());
    if(owner.get()!=impl_->device.get() || (desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX))
        throw std::invalid_argument("Owned copy refuses a foreign device or unknown producer mutex.");
    DeviceScope selected(impl_->cuda_device);
    if(impl_->storage && (impl_->storage->width!=static_cast<int>(desc.Width) || impl_->storage->height!=static_cast<int>(desc.Height) || impl_->storage->format!=desc.Format)) {
        impl_->storage.reset();impl_->copy.reset();impl_->observed_bytes=0;
    } // Release the old registration/texture before allocating its replacement.
    if(!impl_->storage) {
        size_t before{},after{},total{};check(cudaMemGetInfo(&before,&total),"owned_image_residency_before");
        auto copy=std::make_unique<GpuCopyProbe>(impl_->device.get(),false);impl_->receipt=copy->copy(source);
        winrt::com_ptr<ID3D11Texture2D> image;image.copy_from(copy->texture());
        auto storage=std::make_shared<OwnedFrameStorage>(std::move(image),impl_->cuda_device);
        check(cudaMemGetInfo(&after,&total),"owned_image_residency_after");
        impl_->observed_bytes=std::max(storage->bytes(),std::uint64_t(before>after?before-after:0));
        impl_->copy=std::move(copy);impl_->storage=std::move(storage);++impl_->registration_count;
    }else impl_->receipt=impl_->copy->copy(source);
    impl_->copied=true;
}
std::unique_ptr<OwnedFrame> OwnedCopySlot::open(cudaStream_t stream,bool hdr,float white) {
    if(!impl_->copied || !impl_->storage || impl_->storage->leased)throw std::logic_error("No completed owned copy is available for readers.");
    auto frame=std::unique_ptr<OwnedFrame>(new OwnedFrame(impl_->storage,stream,hdr,white));
    frame->copy_bytes=impl_->receipt.bytes;frame->copy_gpu_ms=impl_->receipt.gpu_ms;
    frame->copy_receipt_ms=impl_->receipt.completion_ms;frame->copy_timestamp_valid=impl_->receipt.timestamp_valid;
    impl_->copied=false;return frame;
}
void OwnedCopySlot::discard() {
    if(!impl_->copied || (impl_->storage && impl_->storage->leased))throw std::logic_error("No unread completed copy can be discarded.");
    impl_->copied=false;
}
}
