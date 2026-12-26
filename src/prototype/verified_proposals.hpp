#pragma once
#include "verified_cache.hpp"
#include <okuread/display/geometry.hpp>

namespace okuread::prototype::verified {

// Tiny emits two append-only lists per level. Remember the count at each
// submitted tile boundary on the same stream, without a per-tile host wait.
// The planner consumes a union of cells and a set of tall-component guards.
// Neither the order of those sets nor the originating tile is significant.
class ProposalLevel {
    struct Counts { int cells{}, tall{}; };
    struct Miss { Digest key{}; bool verified{}; };
    std::vector<Miss> misses_;
    std::vector<gpu::Region> cells_,tall_;
    Bytes payload_;
    std::span<int> boundaries_;
    int limit_{};

    static void restore(std::vector<gpu::Region>& out,const unsigned char* data,int count) {
        if(!count)return;
        const auto first=out.size();
        out.resize(first+count);
        std::memcpy(out.data()+first,data,size_t(count)*sizeof(gpu::Region));
    }
public:
    static constexpr size_t max_tiles=64;

    ProposalLevel()=default;
    ProposalLevel(bool enabled,size_t tiles,int limit,std::span<int> boundaries):limit_(limit) {
        if(enabled && tiles>1 && tiles<=max_tiles && boundaries.size()>=2*tiles) {
            boundaries_=boundaries.first(2*tiles);
            misses_.reserve(tiles);
        }
    }

    bool reuse(State& cache,const gpu::Image& image,const Tile& tile,int divisor,float threshold,bool collect_all) {
        if(boundaries_.empty())return false;
        const auto r=tile.valid;
        const gpu::WindowSlot window{r.x*divisor,r.y*divisor,0,0,r.width,r.height,divisor};
        gpu::Region samples{};
        Digest key{};
        if(regionalproof::window(window,image.width,image.height,samples)) {
            auto descriptor=cache.authority;
            string(descriptor,collect_all?"tiny-proposals-and-components-v2":"tiny-proposals-and-tall-guards-v1");
            for(int v:{r.x,r.y,r.width,r.height,tile.scaled.width,tile.scaled.height,divisor})u64(descriptor,v);
            append(descriptor,&threshold,sizeof(threshold));
            if(cache.regional(descriptor,std::span(&samples,1),key))
                return lookup(cache.detector,&key,divisor==1);
        }
        return lookup(cache.detector,nullptr,divisor==1);
    }

    // Each miss contributes an entry, including tiles that cannot be proved.
    bool lookup(Cache& cache,const Digest* key,bool guards_allowed) {
        if(boundaries_.empty())return false;
        if(key && cache.get(*key,payload_)) {
            Counts n;
            if(payload_.size()<sizeof(n))throw std::runtime_error("Truncated Tiny proposal metadata.");
            std::memcpy(&n,payload_.data(),sizeof(n));
            if(n.cells<0 || n.cells>limit_ || n.tall<0 || n.tall>limit_ || (!guards_allowed && n.tall) ||
               payload_.size()!=sizeof(n)+(size_t(n.cells)+n.tall)*sizeof(gpu::Region))
                throw std::runtime_error("Invalid Tiny proposal metadata.");
            // If the combination would overflow, submit the tile normally.
            // The usual level bounds and serial recovery still decide coverage.
            if(cells_.size()+n.cells<=size_t(limit_) && tall_.size()+n.tall<=size_t(limit_)) {
                const auto* first=payload_.data()+sizeof(n);
                restore(cells_,first,n.cells);
                restore(tall_,first+size_t(n.cells)*sizeof(gpu::Region),n.tall);
                return true;
            }
        }
        if(misses_.size()>=boundaries_.size()/2)throw std::runtime_error("Too many Tiny tiles.");
        misses_.push_back(key ? Miss{*key,true} : Miss{});
        return false;
    }

    // index counts the tiles without a saved proposal, in their given order.
    void mark(size_t index,const int* device_counts,cudaStream_t stream) const {
        if(boundaries_.empty())return;
        if(index>=misses_.size())throw std::logic_error("Missing Tiny tile.");
        check(cudaMemcpyAsync(boundaries_.data()+2*index,device_counts,2*sizeof(int),
            cudaMemcpyDeviceToHost,stream),"tiny_proposal_boundaries");
    }

    int reused_cells() const { return int(cells_.size()); }
    int reused_tall() const { return int(tall_.size()); }

    // Called only after the level's readback, including any overflow prefix.
    void combine(Cache& cache,gpu::Region* cells,int& found,gpu::Region* tall,int& guards) {
        if(boundaries_.empty())return;
        if(found<0 || found>limit_-reused_cells() || guards<0 || guards>limit_-reused_tall() ||
           (!tall && (guards || !tall_.empty())))throw std::runtime_error("Invalid Tiny level bounds.");
        Counts last{};
        for(size_t i=0;i<misses_.size();++i) {
            const Counts end{boundaries_[2*i],boundaries_[2*i+1]};
            if(end.cells<last.cells || end.cells>found || end.tall<last.tall || end.tall>guards)
                throw std::runtime_error("Invalid Tiny tile bounds.");
            if(misses_[i].verified) {
                const Counts n{end.cells-last.cells,end.tall-last.tall};
                payload_.clear();
                append(payload_,&n,sizeof(n));
                if(n.cells)append(payload_,cells+last.cells,size_t(n.cells)*sizeof(gpu::Region));
                if(n.tall)append(payload_,tall+last.tall,size_t(n.tall)*sizeof(gpu::Region));
                cache.put(misses_[i].key,payload_);
            }
            last=end;
        }
        if(last.cells!=found || last.tall!=guards)throw std::runtime_error("Incomplete Tiny level metadata.");
        std::copy(cells_.begin(),cells_.end(),cells+found);
        if(tall)std::copy(tall_.begin(),tall_.end(),tall+guards);
        found+=reused_cells();
        guards+=reused_tall();
    }
};
}
