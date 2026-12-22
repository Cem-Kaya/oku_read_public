#pragma once
#include "detection_merge.hpp"
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <stdexcept>
#include <vector>
#include <unordered_map>

namespace okuread::prototype {

struct Box {
    float left{}, top{}, right{}, bottom{};
    bool operator==(const Box&) const = default;
};
struct Candidate {
    gpu::Quad quad;
    bool edge{}, recognition_retry{}, fragment_retry{}, reframed{}, clipped{};
    unsigned char cut{};
    DetectionTileEnds tile_ends;
    unsigned seam_group{};
    bool seam_window{};
};

class Index {
public:
    std::vector<size_t> nearby(Box box) const;
    void add(Box box, size_t index);
private:
    template<class Callback> static void visit(Box box, Callback callback) {
        constexpr float cell = 128;
        const int x0 = static_cast<int>(std::floor(box.left / cell));
        const int x1 = static_cast<int>(std::floor(box.right / cell));
        const int y0 = static_cast<int>(std::floor(box.top / cell));
        const int y1 = static_cast<int>(std::floor(box.bottom / cell));
        if(x1 < x0 || y1 < y0 || static_cast<std::int64_t>(x1 - x0 + 1) * (y1 - y0 + 1) > 16384)
            throw std::length_error("Text geometry exceeds its spatial bound.");
        for(int y = y0; y <= y1; ++y)
            for(int x = x0; x <= x1; ++x)
                callback((static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y));
    }
    std::unordered_map<std::uint64_t, std::vector<size_t>> buckets_;
};

inline Box bounds(const float* points) {
    Box box{points[0],points[1],points[0],points[1]};
    for(int i=1;i<4;++i) { box.left=std::min(box.left,points[i*2]);box.right=std::max(box.right,points[i*2]);box.top=std::min(box.top,points[i*2+1]);box.bottom=std::max(box.bottom,points[i*2+1]); }
    return box;
}
inline float area(Box a) { return std::max(0.0F,a.right-a.left)*std::max(0.0F,a.bottom-a.top); }
inline float intersection(Box a,Box b) { return area({std::max(a.left,b.left),std::max(a.top,b.top),std::min(a.right,b.right),std::min(a.bottom,b.bottom)}); }
inline float recognition_width(const gpu::Quad& q) {
    return q.ribbon.valid ? static_cast<float>(q.ribbon.Width()) : std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]);
}
inline float recognition_height(const gpu::Quad& q) {
    return q.ribbon.valid ? static_cast<float>(q.ribbon.Height()) : std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);
}
inline float width(const gpu::Quad& q) { return recognition_width(q); }
inline float height(const gpu::Quad& q) { return recognition_height(q); }

inline std::vector<size_t> Index::nearby(Box box) const {
    std::vector<size_t> result;
    visit(box,[&](std::uint64_t key) { if(const auto it=buckets_.find(key);it!=buckets_.end())result.insert(result.end(),it->second.begin(),it->second.end()); });
    std::sort(result.begin(),result.end());result.erase(std::unique(result.begin(),result.end()),result.end());return result;
}
inline void Index::add(Box box,size_t index) { visit(box,[&](std::uint64_t key) { buckets_[key].push_back(index); }); }

}
