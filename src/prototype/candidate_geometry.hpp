#pragma once
#include "detection_merge.hpp"
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>
#include <vector>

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

// Finds the boxes near a place on the page. Every box is listed in the cells of
// a coarse grid that it touches. A read asks for the neighbours of each label
// and word several times, so the cells share two arrays, and a lookup needs
// memory of its own only in a crowd.
class Index {
public:
    // The boxes near one place, in ascending order, each once.
    class Nearby {
    public:
        const std::uint32_t* begin() const noexcept { return more_.empty()?few_.data():more_.data(); }
        const std::uint32_t* end() const noexcept { return begin()+count_; }
        [[nodiscard]] bool empty() const noexcept { return !count_; }
    private:
        friend class Index;
        void add(std::uint32_t index) {
            if(count_<few_.size()) { few_[count_++]=index;return; }
            if(more_.empty())more_.assign(few_.begin(),few_.end());
            more_.push_back(index);++count_;
        }
        void order() {
            auto* first=more_.empty()?few_.data():more_.data();
            std::sort(first,first+count_);
            count_=static_cast<size_t>(std::unique(first,first+count_)-first);
        }
        std::array<std::uint32_t,64> few_;
        std::vector<std::uint32_t> more_;
        size_t count_{};
    };
    Nearby nearby(Box box) const;
    void add(Box box, size_t index);
private:
    // Links count from one, so that zero ends a list and marks a free cell.
    struct Cell { std::uint64_t key{};std::uint32_t newest{}; };
    struct Link { std::uint32_t box,older; };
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
    // Where the cell of this key is, or the free place that it would take.
    static size_t place(const std::vector<Cell>& cells,std::uint64_t key) noexcept {
        const auto mask=cells.size()-1;
        auto i=static_cast<size_t>((key*0x9E3779B97F4A7C15ULL)>>32)&mask;
        while(cells[i].newest && cells[i].key!=key)i=(i+1)&mask;
        return i;
    }
    std::vector<Cell> cells_; // A power of two, at most half of them in use.
    std::vector<Link> links_;
    size_t used_{};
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

inline Index::Nearby Index::nearby(Box box) const {
    Nearby result;
    visit(box,[&](std::uint64_t key) {
        if(cells_.empty())return;
        for(auto link=cells_[place(cells_,key)].newest;link;link=links_[link-1].older)result.add(links_[link-1].box);
    });
    result.order();
    return result;
}
inline void Index::add(Box box,size_t index) {
    visit(box,[&](std::uint64_t key) {
        if(2*(used_+1)>cells_.size()) {
            std::vector<Cell> larger(std::max<size_t>(256,2*cells_.size()));
            for(const auto& cell:cells_)if(cell.newest)larger[place(larger,cell.key)]=cell;
            cells_=std::move(larger);
        }
        auto& cell=cells_[place(cells_,key)];
        if(!cell.newest) { cell.key=key;++used_; }
        links_.push_back({static_cast<std::uint32_t>(index),cell.newest});
        cell.newest=static_cast<std::uint32_t>(links_.size());
    });
}

}
