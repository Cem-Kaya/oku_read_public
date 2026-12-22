#pragma once
#include "recognition_words.hpp"
#include "verified_cache.hpp"

namespace okuread::prototype::verified {
// The complete CTC packet includes valid lengths and the weakest blank
// confidence used to decide which Small crops must be retried on Medium.
struct TokenPacket {
    std::span<int> counts;
    std::span<gpu::Token> tokens;

    // A fixed, unpacked row has one count and a full 'steps' token stride.
    std::span<const gpu::Token> sample(size_t index,size_t steps) const {
        if(!steps || index>=counts.size() || index>=tokens.size()/steps ||
           counts[index]<0 || size_t(counts[index])>steps)
            throw std::runtime_error("Invalid retry tensor.");
        return tokens.subspan(index*steps,size_t(counts[index]));
    }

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
    u64(descriptor,gpu::EncodingBits(q));
    append(descriptor,q.xy,sizeof(q.xy));
    const auto& r=q.ribbon;
    const double values[]{r.ox,r.oy,r.ux,r.uy,r.vx,r.vy,r.a,r.b,r.c,r.h0,r.h1,r.start,r.end,
                          r.protectLeft,r.protectTop,r.protectRight,r.protectBottom};
    append(descriptor,values,sizeof(values));
    u64(descriptor,r.valid);
    u64(descriptor,r.unsupported);
}

// Every cache scope binds the engine, tensor shape, sampling policy and
// CTC readout.
struct RecognitionIdentity {
    static constexpr std::uint64_t format_version=2;
    const std::string& plan;
    std::array<std::int64_t,4> shape;
    int steps,classes,readout;
    bool normalize_labels;

    Bytes descriptor(const Bytes& authority,const std::string& scope,size_t crops) const {
        auto out=authority;
        out.reserve(out.size()+256+crops*224);
        u64(out,format_version);
        string(out,scope);
        string(out,plan);
        for(auto d:shape)u64(out,d);
        u64(out,steps);
        u64(out,classes);
        u64(out,readout);
        u64(out,normalize_labels);
        return out;
    }
};

inline Bytes batch_descriptor(const Bytes& authority,const RecognitionIdentity& identity,
                              const RecognizerCall& call,std::span<const gpu::Quad> input) {
    auto out=identity.descriptor(authority,call.packed?"recognizer-packed-CTC":"recognizer-whole-batch-CTC",call.count);
    u64(out,call.rows());
    if(call.packed) {
        u64(out,call.gap);
        u64(out,call.layout.slots);
        for(int k=0;k<call.layout.slots;++k) {
            const auto& slot=call.layout.slot[k];
            u64(out,slot.crop-call.first);
            u64(out,slot.row);
            u64(out,slot.offset);
            u64(out,slot.width);
        }
    }
    for(const auto& q:input.subspan(call.first,call.count))describe_crop(out,q);
    return out;
}

inline void record_hits(State& cache,size_t hits,bool prepared=false) {
    cache.rec_hits+=hits;
    if(!prepared)cache.rec_preprocess_skipped+=hits;
}

// Unpacked fixed Medium rows are independent. Compact misses in order and
// retain their proofs in that same order until their GPU results return.
class RetryRows {
    struct Proof { Digest key{}; bool valid{}; };
    std::vector<Proof> misses_;
public:
    template<class Accept,class Cancelled>
    bool gather(State& cache,const gpu::Image& image,std::span<const gpu::Quad> geometry,
                std::vector<size_t>& pending,Bytes descriptor,std::span<gpu::Token> tokens,
                bool inject_bad_count,Accept accept,Cancelled cancelled) {
        const auto prefix=descriptor.size();
        Bytes payload;
        int count{};
        const TokenPacket row{{&count,1},tokens};
        misses_.reserve(pending.size());
        for(const auto index:pending) {
            if(cancelled())return false;
            const auto& q=geometry[index];
            Proof proof;
            gpu::Region region{};
            if(regionalproof::recognizer(q,image.width,image.height,region)) {
                descriptor.resize(prefix);
                describe_crop(descriptor,q);
                proof.valid=cache.regional(descriptor,std::span(&region,1),proof.key);
            }
            if(proof.valid && cache.recognizer.get(proof.key,payload)) {
                row.restore(payload);
                if(inject_bad_count)count=-1;
                accept(index,row.sample(0,tokens.size()));
                record_hits(cache,1);
            } else {
                pending[misses_.size()]=index;
                misses_.push_back(proof);
            }
        }
        pending.resize(misses_.size());
        return true;
    }

    void save(State& cache,size_t destination,TokenPacket packet,size_t index,size_t steps) const {
        const auto& proof=misses_.at(destination);
        if(!proof.valid)return;
        const TokenPacket row{packet.counts.subspan(index,1),packet.tokens.subspan(index*steps,steps)};
        row.save(cache.recognizer,proof.key);
        ++cache.rec_new;
    }
};

// One label's reading in a shared row. Its neighbours are not part of the
// identity: across a wide gap they change a reading far less than the
// detector's own rounding does, and a page keeps most labels between reads.
inline bool label_key(State& cache,const gpu::Image& image,const gpu::Quad& label,const Digest& identity,Digest& key) {
    gpu::Region region;
    if(!regionalproof::recognizer(label,image.width,image.height,region))return false;
    Bytes descriptor;
    descriptor.reserve(256);
    append(descriptor,identity.data(),identity.size());
    describe_crop(descriptor,label);
    return cache.regional(descriptor,std::span(&region,1),key);
}

// Reads the labels of packed calls that have no saved reading. A row without
// any known label keeps its plan, so a page read for the first time runs
// exactly the planned rows. The rest are packed again into fewer rows.
class PackedRows {
    struct Result {
        std::vector<int> counts;
        std::vector<gpu::Token> tokens;
    };
    struct Destination {
        int* count{};
        std::span<gpu::Token> tokens;
        Digest key{};
        bool verified{};
    };
    struct Batch {
        std::vector<Destination> targets;
        gpu::PackLayout layout;
        TokenPacket result;
    };
    static constexpr size_t limit=16;
    std::array<Result,limit> ready_;
    size_t begin_{},end_{};

    // A blank label keeps its first token: it holds the weakest confidence.
    static size_t kept(int count,size_t room) {
        return std::min(room,size_t(std::max(count,1)));
    }
    static void save(Cache& cache,const Destination& label) {
        // An invalid count stops the read. It must not outlive it.
        if(!label.verified || *label.count<0 || size_t(*label.count)>label.tokens.size())return;
        TokenPacket{{label.count,1},label.tokens.first(kept(*label.count,label.tokens.size()))}.save(cache,label.key);
    }
    static void restore(const Destination& label,const Bytes& payload) {
        int count{};
        if(payload.size()<sizeof(count))throw std::runtime_error("Truncated cached label.");
        std::memcpy(&count,payload.data(),sizeof(count));
        if(count<0 || size_t(count)>label.tokens.size())throw std::runtime_error("Invalid cached label.");
        TokenPacket{{label.count,1},label.tokens.first(kept(count,label.tokens.size()))}.restore(payload);
    }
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
        Batch next;
        std::array<Batch,group_calls> group;
        size_t queued{},counts{};
        const auto label_tokens=[&](std::span<gpu::Token> tokens,const gpu::PackSlot& slot) {
            const auto first=size_t(slot.offset)*steps/gpu::pack_width;
            const auto count=(size_t(slot.width)*steps+gpu::pack_width-1)/gpu::pack_width;
            return tokens.subspan(size_t(slot.row)*steps+first,std::min(count,size_t(steps)-first));
        };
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
            for(auto& batch:std::span(group).first(queued)) {
                for(size_t k=0;k<batch.targets.size();++k) {
                    const auto& label=batch.targets[k];
                    *label.count=batch.result.counts[k];
                    std::ranges::copy(label_tokens(batch.result.tokens,batch.layout.slot[k]),label.tokens.begin());
                    save(cache,label);
                }
            }
            counts=queued=0;
        };
        const auto flush=[&]{
            if(!next.layout.rows)return true;
            if(stop())return false;
            if(counts+next.layout.slots>count_capacity)drain();
            next.result=submit(next.layout,queued,counts);
            if(next.result.counts.size()<size_t(next.layout.slots) || next.result.tokens.size()!=size_t(next.layout.rows)*steps)
                throw std::runtime_error("Invalid packed recognition result.");
            counts+=next.layout.slots;
            group[queued]=std::move(next);
            next={};
            if(++queued==group_calls)drain();
            return true;
        };
        struct Row {
            std::vector<gpu::PackSlot> slots;
            std::vector<Destination> targets;
            void clear() {slots.clear();targets.clear();}
        };
        const auto add=[&](Row& row) {
            if(next.layout.rows==gpu::recognition_batch || next.layout.slots+row.slots.size()>size_t(gpu::pack_capacity))
                if(!flush())return false;
            for(auto& slot:row.slots) {
                slot.row=next.layout.rows;
                next.layout.slot[next.layout.slots++]=slot;
            }
            next.targets.insert(next.targets.end(),row.targets.begin(),row.targets.end());
            next.layout.rowFirst[++next.layout.rows]=next.layout.slots;
            return true;
        };
        Row missing;
        std::vector<Row> loose;
        while(end_<calls.size() && end_-begin_<limit && calls[end_].packed){
            if(stop())return false;
            const auto& layout=calls[end_].layout;
            auto& saved=ready_[end_-begin_];
            saved.counts.resize(layout.slots);
            saved.tokens.resize(size_t(layout.rows)*steps);
            for(int row=0;row<layout.rows;++row){
                missing.clear();
                const int first=layout.rowFirst[row],last=layout.rowFirst[row+1];
                for(int k=first;k<last;++k) {
                    const auto& slot=layout.slot[k];
                    Destination label{&saved.counts[k],label_tokens(saved.tokens,slot)};
                    label.verified=proof(slot,label.key);
                    if(label.verified && cache.get(label.key,payload)) {
                        restore(label,payload);
                        ++hits;
                        continue;
                    }
                    missing.slots.push_back(slot);
                    missing.targets.push_back(label);
                }
                if(missing.slots.size()==size_t(last-first)) {
                    if(!add(missing))return false;
                    continue;
                }
                for(size_t k=0;k<missing.slots.size();++k) {
                    auto slot=missing.slots[k];
                    slot.offset=0;
                    auto place=loose.begin();
                    for(;place!=loose.end();++place) {
                        const auto& end=place->slots.back();
                        const int offset=end.offset+(end.width+7)/8*8+calls[end_].gap;
                        if(offset+slot.width>gpu::pack_width || place->slots.size()==size_t(gpu::pack_capacity))continue;
                        slot.offset=offset;
                        break;
                    }
                    if(place==loose.end())place=loose.insert(loose.end(),Row{});
                    place->slots.push_back(slot);
                    place->targets.push_back(missing.targets[k]);
                }
            }
            ++end_;
        }
        for(auto& row:loose)if(!add(row))return false;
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
