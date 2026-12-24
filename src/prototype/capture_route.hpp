#pragma once
#include <algorithm>
#include <compare>
#include <cstdint>
#include <span>
#include <initializer_list>
#include <optional>
#include <vector>

namespace okuread::prototype {
// The display adapter identifies the output. The frame adapter owns the
// Windows capture pool, the GPU copy and CUDA interop. On hybrid laptops the
// latter may have no outputs of its own.
struct CaptureRoute {
    std::uint64_t display_adapter{},frame_adapter{};
    int cuda_device{-1};
    bool operator==(const CaptureRoute&) const = default;
    [[nodiscard]] bool hybrid() const noexcept { return display_adapter!=frame_adapter; }
};

// Include every active source and target in the snapshot identity, including
// cloned outputs. The paths are sorted so enumeration order cannot change it.
struct DisplayPath {
    std::uint64_t source{},target{};
    std::uint32_t source_id{},target_id{};
    auto operator<=>(const DisplayPath&) const = default;
};

// CUDA ordinals are independent. Preserve their indices across failures
// so DXGI interop cannot accidentally select an unconfigured primary context.
template<class Configure>
std::vector<int> configured_cuda_devices(int count, Configure configure) {
    std::vector<int> devices;
    for (int ordinal=0;ordinal<count;++ordinal)
        if (configure(ordinal)) devices.push_back(ordinal);
    return devices;
}

// Prefer any local path in a clone group. If all are on other adapters,
// keep the actual source identity even when Windows supplies a remote frame.
template<class Adapters,class Probe>
std::optional<CaptureRoute> choose_capture_route(std::span<const DisplayPath> paths,Adapters& adapters,Probe probe) {
    if(paths.empty())return std::nullopt;
    for(const bool local:{true,false})for(auto& adapter:adapters) {
        const bool owns=std::any_of(paths.begin(),paths.end(),[&](const auto& path){return path.source==adapter.id;});
        if(owns!=local)continue;
        if(const int cuda=probe(adapter);cuda>=0)
            return CaptureRoute{local?adapter.id:paths.front().source,adapter.id,cuda};
    }
    return std::nullopt;
}
template<class Adapters,class Probe>
std::optional<CaptureRoute> choose_capture_route(std::uint64_t display,Adapters& adapters,Probe probe) {
    const DisplayPath path{display};
    return choose_capture_route(std::span(&path,1),adapters,probe);
}
}
