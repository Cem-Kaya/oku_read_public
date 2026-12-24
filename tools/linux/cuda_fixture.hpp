#pragma once
#include "pipeline.hpp"
#include <cuda_runtime.h>

// Offscreen fixture boundary only. Capture implementations supply gpu::Image
// directly to Pipeline, without a pixel round trip through the host.
inline okuread::prototype::OcrResult analyze_cuda_fixture(const std::filesystem::path& data,
        std::span<const std::uint8_t> pixels,int width,int height,unsigned scale) {
    using namespace okuread::prototype;
    select_device(0);
    const auto progress=[](const std::string&) {};
    const auto cancel=[] { return false; };
    Pipeline pipeline(data,0,progress,nullptr,StreamPriority::normal,cancel,false,true);
    struct Surface {
        Pipeline& pipeline;
        cudaArray_t array{};
        cudaSurfaceObject_t surface{};
        ~Surface() {
            pipeline.wait();
            if(surface)check(cudaDestroySurfaceObject(surface),"fixture_destroy");
            if(array)check(cudaFreeArray(array),"fixture_free");
        }
    } image{pipeline};
    const auto channels=cudaCreateChannelDesc<uchar4>();
    check(cudaMallocArray(&image.array,&channels,width,height,cudaArraySurfaceLoadStore),"fixture_array");
    const size_t pitch=static_cast<size_t>(width)*4;
    check(cudaMemcpy2DToArrayAsync(image.array,0,0,pixels.data(),pitch,pitch,height,
          cudaMemcpyHostToDevice,pipeline.stream()),"fixture_upload");
    cudaResourceDesc resource{};
    resource.resType=cudaResourceTypeArray;
    resource.res.array.array=image.array;
    check(cudaCreateSurfaceObject(&image.surface,&resource),"fixture_surface");
    auto result=pipeline.analyze({image.surface,width,height},{},scale,cancel,progress);
    if(!result.complete || result.cancelled)throw std::runtime_error("Incomplete CUDA reading.");
    return result;
}
