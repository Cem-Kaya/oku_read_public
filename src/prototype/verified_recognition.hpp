#pragma once
#include "recognition_words.hpp"
#include "verified_cache.hpp"

namespace okuread::prototype::verified {
// The complete CTC packet includes valid lengths and the weakest blank
// confidence used to decide which Small crops must be retried on Medium.
struct TokenPacket {
    std::span<int> counts;
    std::span<gpu::Token> tokens;

    void restore(const Bytes& payload) const {
        if(payload.size()!=counts.size_bytes()+tokens.size_bytes())
            throw std::runtime_error("Truncated cached token batch.");
        std::memcpy(counts.data(),payload.data(),counts.size_bytes());
        std::memcpy(tokens.data(),payload.data()+counts.size_bytes(),tokens.size_bytes());
    }
    void save(Cache& cache,const Digest& key) const {
        Bytes payload;
        payload.reserve(counts.size_bytes()+tokens.size_bytes());
        append(payload,counts.data(),counts.size_bytes());
        append(payload,tokens.data(),tokens.size_bytes());
        cache.put(key,payload);
    }
};
// Include the actual sampling window. Two windows on the same curved
// line can share a bounding box while sampling different columns.
inline void describe_crop(Bytes& descriptor,const gpu::Quad& q) {
    u64(descriptor,q.validWidth);
    u64(descriptor,q.internalEdges);
    append(descriptor,q.xy,sizeof(q.xy));
    const auto& r=q.ribbon;
    const double values[]{r.ox,r.oy,r.ux,r.uy,r.vx,r.vy,r.a,r.b,r.c,r.h0,r.h1,r.start,r.end,
                          r.protectLeft,r.protectTop,r.protectRight,r.protectBottom};
    append(descriptor,values,sizeof(values));
    u64(descriptor,r.valid);
    u64(descriptor,r.unsupported);
}

// Position within the model batch is independent. Every crop in a row
// affects its neighbours, so the row is the smallest reusable unit.
inline bool packed_row_key(State& cache,const gpu::Image& image,std::span<const gpu::Quad> geometry,
                           std::span<const gpu::PackSlot> slots,int steps,int classes,bool medium_retry,Digest& key) {
    if(slots.empty() || slots.size()>gpu::pack_capacity)return false;
    auto descriptor=cache.authority;
    descriptor.reserve(descriptor.size()+96+slots.size()*224);
    // The frame authority contains both plan digests. Equal pixels and
    // slot boundaries can still have different outputs on the two models.
    string(descriptor,medium_retry?"medium-packed-retry-N8-W1024-v1":"small-packed-row-N8-W1024-v1");
    u64(descriptor,steps);u64(descriptor,classes);u64(descriptor,slots.size());
    std::array<gpu::Region,gpu::pack_capacity> regions;
    for(size_t k=0;k<slots.size();++k) {
        const auto& slot=slots[k];
        if(slot.crop<0 || size_t(slot.crop)>=geometry.size())return false;
        const auto& q=geometry[slot.crop];
        u64(descriptor,slot.offset);u64(descriptor,slot.width);
        describe_crop(descriptor,q);
        if(!regionalproof::recognizer(q,image.width,image.height,regions[k]))return false;
    }
    return cache.regional(descriptor,std::span(regions).first(slots.size()),key);
}

// Individual W1024 rows in a fixed N=8 recognition call are independent samples.
// Reuse always binds the entire row, including the spacing and pixels of
// every neighbour. Only the row's batch position and absolute crop indexes
// may change. Scatter back to the original plan before any doubt decisions.
class PackedRows {
    struct Result {
        std::vector<int> counts;
        std::vector<gpu::Token> tokens;
    };
    struct Destination {
        TokenPacket row;
        Digest key{};
        bool verified{};
    };
    struct Batch {
        std::array<Destination,gpu::recognition_batch> targets;
        TokenPacket result;
        int rows{};
    };
    static constexpr size_t limit=16;
    std::array<Result,limit> ready_;
    size_t begin_{},end_{};
public:
    // At most sixteen logical calls are staged on the CPU. Each physical
    // dispatch still fits one ordinary preallocated N=8 input and readback.
    // The device buffers are reused in stream order. A group shares one
    // existing wait but each download has its own preallocated host span.
    static constexpr size_t group_calls=4;
    static constexpr size_t count_capacity=2*gpu::pack_capacity;
    template<class Proof,class Submit,class Finish,class Cancelled>
    bool gather(Cache& cache,std::span<const RecognizerCall> calls,size_t index,int steps,
                Proof proof,Submit submit,Finish finish,Cancelled cancelled) {
        if(index<end_)return true;
        begin_=end_=index;
        Bytes payload;
        gpu::PackLayout next{};
        std::array<Destination,gpu::recognition_batch> pending{};
        std::array<Batch,group_calls> group{};
        size_t queued{},counts{};
        const auto stop=[&] {
            if(!cancelled())return false;
            // A live stream can still be writing the shared host spans.
            // Complete submitted work without publishing its pending rows.
            if(queued)finish(queued);
            return true;
        };
        const auto drain=[&] {
            if(!queued)return;
            finish(queued);
            for(size_t k=0;k<queued;++k) {
                auto& batch=group[k];
                const auto& fresh=batch.result;
                size_t first{};
                for(int i=0;i<batch.rows;++i) {
                    auto& dest=batch.targets[i];
                    std::copy_n(fresh.counts.data()+first,dest.row.counts.size(),dest.row.counts.data());
                    std::copy_n(fresh.tokens.data()+size_t(i)*steps,steps,dest.row.tokens.data());
                    first+=dest.row.counts.size();
                    if(dest.verified)dest.row.save(cache,dest.key);
                }
            }
            counts=queued=0;
        };
        const auto flush=[&]{
            if(!next.rows)return true;
            if(stop())return false;
            if(counts+next.slots>count_capacity)drain();
            auto& batch=group[queued];
            batch.targets=pending;
            batch.rows=next.rows;
            batch.result=submit(next,queued,counts);
            if(batch.result.counts.size()<size_t(next.slots) || batch.result.tokens.size()!=size_t(next.rows)*steps)
                throw std::runtime_error("Invalid packed recognition result.");
            counts+=next.slots;
            if(++queued==group_calls)drain();
            next={};
            return true;
        };
        while(end_<calls.size() && end_-begin_<limit && calls[end_].packed){
            if(stop())return false;
            const auto& layout=calls[end_].layout;
            auto& saved=ready_[end_-begin_];
            saved.counts.resize(layout.slots);
            saved.tokens.resize(size_t(layout.rows)*steps);
            for(int row=0;row<layout.rows;++row){
                const int first=layout.rowFirst[row],count=layout.rowFirst[row+1]-first;
                TokenPacket packet{std::span(saved.counts).subspan(first,count),std::span(saved.tokens).subspan(size_t(row)*steps,steps)};
                Digest key{};
                const bool proved=proof(std::span(layout.slot+first,count),key);
                if(proved && cache.get(key,payload)){
                    packet.restore(payload);++hits;
                    continue;
                }
                if(next.rows==gpu::recognition_batch || next.slots+count>gpu::pack_capacity)
                    if(!flush())return false;
                pending[next.rows]={packet,key,proved};
                for(int k=0;k<count;++k){
                    auto slot=layout.slot[first+k];slot.row=next.rows;
                    next.slot[next.slots++]=slot;
                }
                next.rowFirst[++next.rows]=next.slots;
            }
            ++end_;
        }
        if(!flush())return false;
        drain();
        return true;
    }
    size_t hits{};
    TokenPacket packet(size_t index) {
        if(index<begin_ || index>=end_)throw std::logic_error("Unscheduled recognition packet.");
        auto& result=ready_[index-begin_];
        return {result.counts,result.tokens};
    }
};

} // namespace okuread::prototype::verified
