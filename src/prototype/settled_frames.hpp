#pragma once
#include "candidate_geometry.hpp"
#include <cmath>

namespace okuread::prototype {
// Reading a changed tile again finds its unchanged labels a fraction of a
// pixel away from where the last read found them. Either frame is as good as
// the other. Keep the known one, so the label keeps its saved reading and
// does not shift on screen.
class SettledFrames {
    static constexpr float tolerance=.5F;
    static constexpr size_t limit=8192;
    std::vector<gpu::Quad> frames_;
    Index index_;

    static bool plain(const gpu::Quad& q) noexcept {
        return !q.ribbon.valid && !q.ribbon.unsupported;
    }
    void add(const gpu::Quad& q) {
        index_.add(bounds(q.xy),frames_.size());
        frames_.push_back(q);
    }
public:
    void clear() noexcept {
        frames_.clear();
        index_={};
    }
    // Curved lines keep their own fit: corners do not describe them.
    void settle(gpu::Quad& q) {
        if(!plain(q))return;
        const gpu::Quad* known{};
        auto nearest=tolerance;
        for(const auto i:index_.nearby(bounds(q.xy))) {
            const auto& frame=frames_[i];
            float shift{};
            for(int k=0;k<8;++k)shift=std::max(shift,std::abs(frame.xy[k]-q.xy[k]));
            if(shift<=nearest && (!known || shift<nearest)) {
                known=&frame;
                nearest=shift;
            }
        }
        if(known) {
            std::copy(std::begin(known->xy),std::end(known->xy),q.xy);
            q.validWidth=known->validWidth;
            return;
        }
        if(frames_.size()==limit)clear();
        add(q);
    }
};
} // namespace okuread::prototype
