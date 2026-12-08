#pragma once
#include <okuread/prototype/gpu.hpp>
#include <span>
struct CoverageTrial {
 okuread::prototype::gpu::Quad quad;
 okuread::prototype::gpu::DetectorRegion detector;
 okuread::prototype::gpu::Region bounds;
 int kind{},width{},height{},out_width{},out_height{};
};
void verify_coverage(std::span<const CoverageTrial>);
