// Recognition stage: primary & fallback word recognition, Small/Medium packed
// batching, doubt retries, seam-choice resolution, and duplicate suppression.
#include "pipeline_internal.hpp"

#include "verified_recognition.hpp"
#include "recognition_trials.hpp"
#include "recognition_schedule.hpp"
#include "recognition_results.hpp"
#include "retry_parity.hpp"
#include <atomic>

namespace okuread::prototype {

using verified::TokenPacket;
static_assert(compact_retries::full_width==gpu::pack_width && compact_retries::full_batch==gpu::recognition_batch);

enum class ReadingPass { primary, supplemental, fallback };

// One pass owns its order, temporary projections, retry queue and diagnostics.
// Geometry stays in source order outside this boundary. Only publish() can
// submit readings to the stage, after any retries for that source have settled.
template<class Publish>
struct Pipeline::Impl::RecognitionBatch {
private:
    AnalyzeContext& ctx;
    const std::vector<gpu::Quad>& crops;
    std::span<const unsigned> parent;
    std::vector<FlatReading>& early;
    const Publish& publish;
    size_t begin;
    ReadingPass pass;
    bool regional_reuse;
    // Crops from here on repeat an earlier one in another direction.
    size_t repeats;

    Impl& p=ctx.p;
    const gpu::Image& image=ctx.image;
    const bool fallback=pass==ReadingPass::fallback;
    const RecognitionModes mode=recognition_modes(ctx.opts,{
        .routed=bool(p.small_recognizer) && pass!=ReadingPass::supplemental,.compact_medium=bool(p.compact_medium),
        .regional_reuse=regional_reuse,.ahead=ctx.ahead,.testing=p.cache.testing,.cache_enabled=p.cache.enabled});
    const PackPolicy& pack_policy=ctx.opts.pack;
    const bool diagnostic_trace=ctx.opts.diagnostic_trace;
    const bool ordered=mode.buckets || mode.routed;
    const bool focus_squares=mode.pack_labels && square_label_group(std::span(crops).subspan(begin));

    std::vector<gpu::Quad> sampled;
    const std::vector<gpu::Quad>& model_crops=mode.pack_labels?sampled:crops;
    std::vector<WindowCuts> cuts;
    std::vector<char> weak_glyph;
    std::vector<std::vector<Word>> decoded;
    std::vector<std::pair<size_t,float>> audited_blanks;
    std::vector<size_t> retry_order;
    std::span<const size_t> direct_tail;
    retry_parity::Tracker parity{ctx.opts.retry_parity};

    // An unrouted pass has no index array. Do not index it before checking the route.
    bool small_at(std::span<const size_t> indices,size_t position) const {
        return mode.routed && small_recognition_crop(crops[indices[position]]);
    }

    void trace_routed_call(bool small,int samples,int width) const {
        if(!mode.routed || !diagnostic_trace)return;
        std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
    }

    // A small change on screen leaves a few rows to read, and most reads send a
    // few doubtful rows to Medium. Such a call runs in the smallest batch that
    // the model keeps ready: eight, two and four rows, in that order.
    static int batch_rows(const Engine& model,int rows) {
#ifdef OKUREAD_TENSORRT_RTX
        (void)model;(void)rows;
#else
        if(rows<=gpu::short_batch && model.keeps_shapes(2))return gpu::short_batch;
        if(rows<=gpu::half_batch && model.keeps_shapes(3))return gpu::half_batch;
#endif
        return gpu::recognition_batch;
    }
    // The same for a last Small call without a partner: sixteen, eight and two rows.
    static int unpaired_rows(const Engine& model,int rows) {
        if(rows<=gpu::short_batch && model.keeps_shapes(3))return gpu::short_batch;
        return model.keeps_shapes(2)?gpu::recognition_batch:model.rows_per_call();
    }
    // Tell the model when a call had to use a larger batch than its rows need.
    static void report_batch(Engine& model,int rows,int batch) {
#ifdef OKUREAD_TENSORRT_RTX
        (void)model;(void)rows;(void)batch;
#else
        const bool halves=model.rows_per_call()==gpu::recognition_batch;
        const int needed=rows<=gpu::short_batch?gpu::short_batch:halves && rows<=gpu::half_batch?gpu::half_batch:gpu::recognition_batch;
        if(batch>needed)model.want_shapes(3);
#endif
    }

    // Profile only the enqueue interval. Reuse detector events after detection
    // and read them after the existing token wait. A grouped retry needs one
    // distinct event pair per call, even for its partially filled last batch.
    void enqueue_recognition(Engine& model,unsigned upcoming,size_t slot=0) {
        if(ctx.timing)check(cudaEventRecord(ctx.gpu_timing.events.at(2*slot),p.stream.get()),"recognition_begin");
        model.enqueue(p.stream.get(),upcoming);
        if(ctx.timing)check(cudaEventRecord(ctx.gpu_timing.events.at(2*slot+1),p.stream.get()),"recognition_end");
    }
    void measure_inference(PipelineTiming::Inference& stats,size_t slot=0) {
        float ms{};
        check(cudaEventElapsedTime(&ms,ctx.gpu_timing.events.at(2*slot),ctx.gpu_timing.events.at(2*slot+1)),
              "recognition_elapsed");
        stats.gpu_ms+=ms;
        ++stats.calls;
    }

    WindowCuts* cut_for(size_t i) {
        if(i>=crops.size() || !gpu::CutEdges(crops[i]))return nullptr;
        if(cuts.empty())cuts.resize(crops.size()-begin);
        return &cuts[i-begin];
    }
    // Both direct and routed calls publish in source order after retries.
    void publish_final(size_t index,std::vector<Word>& words) {
        if(!cuts.empty() && (gpu::CutEdges(crops[index])&gpu::window_cut_left)) {
            const size_t count=index-begin+1;
            if(auto joined=recover_cut_word(std::span(crops).subspan(begin,count),std::span(cuts).first(count),
                                            std::span(parent).subspan(begin,count),p.dictionary))
                words.insert(words.begin(),std::move(*joined));
        }
        publish(index,words,pass);
    }

    // Use the same preprocessing, token decoding and verified row cache on
    // both passes. All indices map back to the original source crop. Retry
    // calls always use Medium, regardless of how Small classified the crop.
    bool dispatch(std::span<const RecognizerCall> jobs,std::span<const size_t> indices,
                            std::span<const gpu::Quad> input,bool retry_pass) {
        struct RecSlot {size_t first{};bool ready{};Impl::RecognizerPacket* packet{};};
        std::array<RecSlot,4> rec_slots;
        if(ctx.ahead)for(size_t i=0;i<rec_slots.size();++i)rec_slots[i].packet=p.ahead_host_recognition[i].get();

        verified::PackedRows packed_rows;
        // The host buffers serve every read. A cancelled or failed one must not
        // leave the GPU writing to them.
        const struct Drain {
            const Stream& stream;
            const verified::PackedRows& rows;
            ~Drain() { if(rows.outstanding())(void)cudaStreamSynchronize(stream.get()); }
        } drain{p.stream,packed_rows};
        // Queued calls whose time has not been read yet.
        std::array<bool,gpu::queued_batches> measured{};
        for(size_t call_index=0;call_index<jobs.size();++call_index) {
            const auto& call=jobs[call_index];
            if(ctx.cancelled())return false;
            const size_t first=call.first;const int samples=static_cast<int>(call.count),width=call.width,rows=call.rows();
            const bool small=!retry_pass && small_at(indices,first);
            if(!retry_pass && mode.share_medium && !retry_order.empty() && !small) {
                direct_tail=medium_tail(call,indices);
                if(!direct_tail.empty())break;
            }
            ctx.progress(std::format("Recognizing text: group {}",ctx.result.recognizer_calls+1));
            auto& selected_engine=small?*p.small_recognizer:p.recognizer;
            const bool pad_batch=mode.fixed_batch && rows<=gpu::recognition_batch;
            const bool reuse_rows=mode.reuse_regions && call.packed && !pack_policy.medium && mode.retry_batched && !parity.enabled();
            // Two Small calls fill one batch. The rows of a batch never influence
            // each other, and the second eight take half as long as the first.
            const bool paired=reuse_rows && small && pad_batch && width==gpu::pack_width && selected_engine.rows_per_call()==2*gpu::recognition_batch;
            const auto bind=[&](int used) {
                const int batch=paired?2*gpu::recognition_batch:pad_batch?batch_rows(selected_engine,used):used;
                return selected_engine.bind(std::array<std::int64_t,4>{batch,3,48,width});
            };
            auto binding=bind(rows);
            // Every batch size reads a row alike. Its saved reading serves them all.
            const std::array<std::int64_t,4> shape{pad_batch?gpu::recognition_batch:rows,3,48,width};
            bool recognizer_prepared=false;
            const auto prepare_recognizer=[&](const gpu::PackLayout& layout){
                const int used=call.packed?layout.rows:rows;
                if(reuse_rows)binding=bind(used);
                const int bind_rows=static_cast<int>(binding.output_shape[0]);
                if(call.packed)gpu::RectifyPacked(image,p.crops.get(),layout,binding.input,p.stream.get(),mode.pack_labels);
                else gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(first),samples,binding.input,width,p.stream.get(),mode.pack_labels);
                if(bind_rows>used)check(cudaMemsetAsync(binding.input+static_cast<size_t>(used)*3*48*width,0,static_cast<size_t>(bind_rows-used)*3*48*width*sizeof(float),p.stream.get()),"recognizer_pad_rows");
                check(cudaGetLastError(),"recognizer_preprocess");recognizer_prepared=true;};
            const int steps=static_cast<int>(binding.output_shape[1]),classes=binding.classes;
            if(call.packed && steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
            const auto token_slots=static_cast<size_t>(rows)*steps;
            // Packed counts carry each slot's token count, then its gap-token count.
            const size_t count_ints=call.packed?2*static_cast<size_t>(call.layout.slots):static_cast<size_t>(samples);
            verified::Digest recognizer_key{};verified::Bytes recognizer_payload,recognizer_proof;bool recognizer_hit=false,profiled_call=false;
            bool cache_tokens=p.cache.enabled;
            // Small and Medium row proofs have separate cache identities.
            const verified::RecognitionIdentity identity{selected_engine.plan_digest(),shape,steps,classes,width,mode.pack_labels};
            if(!reuse_rows && (p.cache.enabled || mode.reuse_regions)){
                const auto descriptor=verified::batch_descriptor(p.cache.authority,identity,call,input);
                // The cascade has already checked for a complete frame match.
                // Its regional shortcut requires proof for every crop, including
                // every packed neighbour. Otherwise run that whole batch fresh.
                if(mode.reuse_regions || !p.cache.key(descriptor,recognizer_key,recognizer_proof)){
                    std::vector<gpu::Region> source_regions(static_cast<size_t>(samples));bool bounded=true;
                    for(int i=0;i<samples && bounded;++i)bounded=regionalproof::recognizer(input[first+i],image.width,image.height,source_regions[i]);
                    const bool regional=bounded && p.cache.regional(descriptor,std::span(source_regions.data(),source_regions.size()),recognizer_key);
                    if(mode.reuse_regions)cache_tokens=regional;
                    else if(!regional){
                        prepare_recognizer(call.layout);recognizer_key=p.cache.fingerprint(binding.input,static_cast<size_t>(rows)*3*48*width*sizeof(float),descriptor,p.stream);
                    }
                }
                if(ctx.cancelled())return false;
                recognizer_hit=cache_tokens && p.cache.recognizer.get(recognizer_key,recognizer_payload);
            }
            if(ctx.ahead) {
                auto found=std::find_if(rec_slots.begin(),rec_slots.end(),[&](const RecSlot& slot){return slot.ready && slot.first==first;});
                if(found==rec_slots.end()) {
                    unsigned submitted{};
                    for(size_t next=first;next<input.size() && submitted<rec_slots.size();next+=gpu::recognition_batch) {
                        if(ctx.cancel())break;
                        const int n=static_cast<int>(std::min<size_t>(gpu::recognition_batch,input.size()-next));if(n!=samples)break;
                        auto& slot=rec_slots[submitted];slot.first=next;auto* output=p.ahead_recognition.get()+submitted;
                        gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(next),samples,binding.input,width,p.stream.get(),mode.pack_labels);check(cudaGetLastError(),"ahead_rectify");
                        selected_engine.enqueue(p.stream.get(),2);
                        check(cudaMemsetAsync(output->tokens,0,token_slots*sizeof(gpu::Token),p.stream.get()),"ahead_initialize_tokens");
                        // Pass the tensor width actually bound (always 1024 here:
                        // buckets refuse this path), as the primary decode does.
                        gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(next),width,p.ids.get(),p.scores.get(),output->tokens,output->counts,p.stream.get(),mode.pack_labels,binding.compact_scores());check(cudaGetLastError(),"ahead_decode");
                        check(cudaMemcpyAsync(slot.packet,output,offsetof(Impl::RecognizerPacket,tokens)+token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"ahead_recognition_packet");
                        slot.ready=true;++submitted;++ctx.result.recognizer_calls;
                    trace_routed_call(small,samples,width);
                    }
                    p.stream.wait();if(ctx.cancelled())return false;found=rec_slots.begin();
                }
                verified::append(recognizer_payload,found->packet->counts,size_t(samples)*sizeof(int));
                verified::append(recognizer_payload,found->packet->tokens,token_slots*sizeof(gpu::Token));
                found->ready=false;recognizer_hit=true;
            }
            constexpr size_t row_elements=size_t(3)*48*gpu::pack_width;
            struct Half { gpu::PackLayout layout;size_t slot; };
            std::optional<Half> half;
            const auto packed_packet=[&](const gpu::PackLayout& layout,size_t slot) {
                constexpr size_t batch_tokens=gpu::recognition_batch*(gpu::pack_width/8);
                const size_t tokens=size_t(layout.rows)*steps,counts=size_t(layout.slots);
                if(slot>=gpu::queued_batches || tokens>batch_tokens || counts>gpu::pack_capacity)
                    throw std::logic_error("Packed recognition batch exceeds the reserved host buffers.");
                return TokenPacket{{p.host_counts.reserve(gpu::queued_batches*gpu::pack_capacity)+slot*gpu::pack_capacity,counts},
                                   {p.host_tokens.reserve(gpu::queued_batches*batch_tokens)+slot*batch_tokens,tokens}};
            };
            const auto launch_rows=[&](int rows_bound,size_t slot) {
                binding=selected_engine.bind(std::array<std::int64_t,4>{rows_bound,3,48,width});
                const auto enqueue_begin=ctx.timing?std::chrono::steady_clock::now():ctx.started;
                enqueue_recognition(selected_engine,2,slot);
                measured[slot]=ctx.timing!=nullptr;
                if(ctx.timing)ctx.timing->recognizer_enqueue_ms+=elapsed_ms(enqueue_begin);
                ++ctx.result.recognizer_calls;
                ++p.cache.rec_new;
            };
            const auto decode_half=[&](int first_row,const Half& part) {
                const auto packet=packed_packet(part.layout,part.slot);
                const auto* scores=binding.output+size_t(first_row)*steps*size_t(binding.output_shape[2]);
                check(cudaMemsetAsync(p.tokens.reserve(packet.tokens.size()),0,packet.tokens.size_bytes(),p.stream.get()),"initialize_bounded_token_output");
                gpu::DecodePacked(scores,steps,classes,part.layout,p.ids.reserve(packet.tokens.size()),p.scores.reserve(packet.tokens.size()),
                    p.tokens.get(),p.counts.reserve(2*packet.counts.size()),p.stream.get(),mode.pack_labels,binding.compact_scores());
                check(cudaGetLastError(),"recognizer_decode");
                // Only the slot counts are used. Gap counts stay on the device.
                check(cudaMemcpyAsync(packet.counts.data(),p.counts.get(),packet.counts.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"token_counts_metadata");
                check(cudaMemcpyAsync(packet.tokens.data(),p.tokens.get(),packet.tokens.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_token_metadata");
                check(cudaEventRecord(p.rows_ready[part.slot],p.stream.get()),"packed_rows_ready");
            };
            // The input buffer is reserved for the largest batch at load, so its
            // address is the same for every batch size.
            const auto submit_half=[&](const gpu::PackLayout& layout,size_t slot) {
                auto* input=binding.input+(half?gpu::recognition_batch*row_elements:0);
                gpu::RectifyPacked(image,p.crops.get(),layout,input,p.stream.get(),mode.pack_labels);
                if(layout.rows<gpu::recognition_batch)
                    check(cudaMemsetAsync(input+layout.rows*row_elements,0,(gpu::recognition_batch-layout.rows)*row_elements*sizeof(float),p.stream.get()),"recognizer_pad_rows");
                check(cudaGetLastError(),"recognizer_preprocess");
                if(!half) { half=Half{layout,slot};return packed_packet(layout,slot); }
                launch_rows(2*gpu::recognition_batch,slot);
                decode_half(0,*half);
                decode_half(gpu::recognition_batch,{layout,slot});
                half.reset();
                return packed_packet(layout,slot);
            };
            const auto launch_single_half=[&] {
                if(!half)return;
                const int batch=unpaired_rows(selected_engine,half->layout.rows);
                report_batch(selected_engine,half->layout.rows,batch);
                if(batch>gpu::recognition_batch)
                    check(cudaMemsetAsync(binding.input+gpu::recognition_batch*row_elements,0,(batch-gpu::recognition_batch)*row_elements*sizeof(float),p.stream.get()),"recognizer_pad_rows");
                launch_rows(batch,half->slot);
                decode_half(0,*half);
                half.reset();
            };
            const auto measure_call=[&](size_t slot) {
                if(std::exchange(measured[slot],false))
                    measure_inference(retry_pass?ctx.timing->medium_retry:small?ctx.timing->small_recognition:ctx.timing->medium_recognition,slot);
            };
            const auto submit=[&](const gpu::PackLayout& layout,size_t slot=0){
                if(paired)return submit_half(layout,slot);
                if(reuse_rows || !recognizer_prepared)prepare_recognizer(layout);
                const size_t physical_slots=call.packed?size_t(layout.rows)*steps:token_slots;
                const size_t physical_counts=call.packed?2ULL*layout.slots:count_ints;
                // Verified rows consume only the slot counts. Gap counts remain
                // available in the serial diagnostic path.
                const TokenPacket fresh=reuse_rows?packed_packet(layout,slot):
                    TokenPacket{{p.host_counts.reserve(physical_counts),physical_counts},{p.host_tokens.reserve(physical_slots),physical_slots}};
                const auto replay_before=selected_engine.replay_stats();
                const auto enqueue_begin=ctx.timing?std::chrono::steady_clock::now():ctx.started;
                size_t upcoming=samples==gpu::recognition_batch?(input.size()-first-gpu::recognition_batch)/gpu::recognition_batch:0;
                if(mode.buckets) {
                    upcoming=0;
                    for(size_t next=first+samples;next+samples<=input.size() && upcoming<2;next+=samples) {
                        if(recognition_bucket(crops[indices[next]])!=width || recognition_bucket(crops[indices[next+samples-1]])!=width)break;
                        ++upcoming;
                    }
                }
                if(call.packed) {
                    // Graph capture pays off only for repeated identical shapes on this engine.
                    upcoming=0;
                    for(size_t next=call_index+1;next<jobs.size() && upcoming<2 && (pad_batch || jobs[next].rows()==rows) && (retry_pass || !mode.routed || small_at(indices,jobs[next].first)==small);++next)++upcoming;
                }
                if(pad_batch) {
                    upcoming=2;
                    report_batch(selected_engine,call.packed?layout.rows:rows,static_cast<int>(binding.output_shape[0]));
                }
                if(diagnostic_trace)check(cudaEventRecord(ctx.gpu_timing.events[3],p.stream.get()),"profile_recognizer_begin");
                enqueue_recognition(selected_engine,static_cast<unsigned>(std::min<size_t>(upcoming,2)),slot);
                measured[slot]=ctx.timing!=nullptr;
                if(diagnostic_trace)check(cudaEventRecord(ctx.gpu_timing.events[4],p.stream.get()),"profile_recognizer_inference");
                if(ctx.timing)ctx.timing->recognizer_enqueue_ms+=elapsed_ms(enqueue_begin);
                if(mode.buckets && ctx.opts.bucket_trace){const auto replay_after=selected_engine.replay_stats();std::printf("{\"event\":\"bucket_replay\",\"width\":%d,\"batch\":%d,\"hits\":%llu,\"captures\":%llu,\"memory_bytes\":%zu}\n",width,samples,static_cast<unsigned long long>(replay_after.replays-replay_before.replays),static_cast<unsigned long long>(replay_after.captures-replay_before.captures),selected_engine.memory_bytes());}
                if(cache_tokens || reuse_rows || !ctx.opts.fast_detector_post)check(cudaMemsetAsync(p.tokens.reserve(physical_slots),0,physical_slots*sizeof(gpu::Token),p.stream.get()),"initialize_bounded_token_output");
                else (void)p.tokens.reserve(physical_slots);
                if(call.packed)gpu::DecodePacked(binding.output,steps,classes,layout,p.ids.reserve(physical_slots),p.scores.reserve(physical_slots),
                    p.tokens.reserve(physical_slots),p.counts.reserve(physical_counts),p.stream.get(),mode.pack_labels,binding.compact_scores());
                else gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(first),width,p.ids.reserve(physical_slots),p.scores.reserve(physical_slots),
                    p.tokens.reserve(physical_slots),p.counts.reserve(samples),p.stream.get(),mode.pack_labels,binding.compact_scores());
                check(cudaGetLastError(),"recognizer_decode");
                if(diagnostic_trace){check(cudaEventRecord(ctx.gpu_timing.events[5],p.stream.get()),"profile_recognizer_decode");profiled_call=true;}
                check(cudaMemcpyAsync(fresh.counts.data(),p.counts.get(),fresh.counts.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"token_counts_metadata");
                check(cudaMemcpyAsync(fresh.tokens.data(),p.tokens.get(),fresh.tokens.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_token_metadata");
                if(reuse_rows)check(cudaEventRecord(p.rows_ready[slot],p.stream.get()),"packed_rows_ready");
                else { p.stream.wait();measure_call(slot); }
                ++ctx.result.recognizer_calls;
                if(!retry_pass)trace_routed_call(small,samples,width);
                ++p.cache.rec_new;
                return fresh;
            };
            TokenPacket packet;
            if(reuse_rows){
                // A neighbour can cost a long line a letter. Lines that keep a
                // row each never take a reading from a shared row.
                const auto model=verified::sha(identity.descriptor(p.cache.authority,
                    retry_pass?"medium-packed-label":call.alone?"small-single-label":"small-packed-label",0));
                const auto prove=[&](const gpu::PackSlot& slot,verified::Digest& key) {
                    return verified::label_key(p.cache,image,input[size_t(slot.crop)],model,key);
                };
                const auto wait=[&](size_t slot) { p.stream.wait_for(p.rows_ready[slot]);measure_call(slot); };
                const auto prior=packed_rows.hits;
                if(!packed_rows.gather(p.cache.recognizer,jobs,call_index,steps,prove,
                    verified::PackedModel{submit,launch_single_half,wait},[&]{return ctx.cancelled();}))return false;
                verified::record_hits(p.cache,packed_rows.hits-prior);
                packet=packed_rows.packet(call_index);
            }else if(recognizer_hit){
                packet={{p.host_counts.reserve(count_ints),count_ints},{p.host_tokens.reserve(token_slots),token_slots}};
                packet.restore(recognizer_payload);
                if(!ctx.ahead)verified::record_hits(p.cache,1,recognizer_prepared);
            }else packet=submit(call.layout);
            if((recognizer_hit || (reuse_rows && packed_rows.hits)) && ctx.opts.test_bad_count)
                packet.counts[0]=-1;
            if(diagnostic_trace && profiled_call){
                float inference{},decode{};check(cudaEventElapsedTime(&inference,ctx.gpu_timing.events[3],ctx.gpu_timing.events[4]),"profile_recognizer_inference_elapsed");
                check(cudaEventElapsedTime(&decode,ctx.gpu_timing.events[4],ctx.gpu_timing.events[5]),"profile_recognizer_decode_elapsed");
                std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_call_profile\",\"packed\":%s,\"small\":%s,\"rows\":%d,\"inference_ms\":%.6f,\"decode_ms\":%.6f}\n",call.packed?"true":"false",small?"true":"false",rows,inference,decode);
            }
            if(call.packed && diagnostic_trace){
                int gap_tokens{},columns{};for(int k=0;k<call.layout.slots;++k){gap_tokens+=std::max(0,packet.counts[call.layout.slots+k]);columns+=call.layout.slot[k].width;}
                std::fprintf(diagnostic_output(),"{\"event\":\"packed_call\",\"small\":%s,\"retry\":%s,\"fallback\":%s,\"rows\":%d,\"crops\":%d,\"crop_columns\":%d,\"gap\":%d,\"gap_tokens\":%d}\n",small?"true":"false",retry_pass?"true":"false",fallback?"true":"false",rows,samples,columns,call.gap,gap_tokens);
            }
            for(int sample=0;sample<samples;++sample) {
                const int slot=call.packed?call.slot_of[static_cast<size_t>(sample)]:sample;
                const auto n=packet.counts[slot];if(n<0 || n>steps)throw std::runtime_error("OCR produced an invalid probability tensor.");
                const auto index=ordered?indices[first+static_cast<size_t>(sample)]:first+static_cast<size_t>(sample);
                const auto* sample_tokens=call_tokens(call,sample,packet.tokens.data(),steps);
                // CTC indices cover the valid crop prefix, not the padded bucket
                // canvas. Match the pinned caller's denominator before projection.
                const auto valid_steps=recognition_steps(steps,width,model_crops[index].validWidth);
                const bool speculative=index>=crops.size();
                const auto& window=speculative?early[index-crops.size()].source:crops[index];
                auto* cut=cut_for(index);
                auto words=decode_recognition_words(window,std::span(sample_tokens,static_cast<size_t>(n)),valid_steps,p.dictionary,
                                                    speculative?0:parent[index],cut);
                if(retry_pass && parity.enabled())parity.compare(diagnostic_output(),index,fallback,crops[index],decoded[index],words,std::span(sample_tokens,static_cast<size_t>(n)));
                if(small){
                    float minimum=1,mean=0;for(int j=0;j<n;++j){minimum=std::min(minimum,sample_tokens[j].confidence);mean+=sample_tokens[j].confidence;}if(n)mean/=n;
                    const bool low_word=(cut && cut->weak) ||
                        std::any_of(words.begin(),words.end(),[](const Word& w){return w.confidence<minimum_reading_confidence;});
                    // Numeric signals from fresh Small output, without truth or page identity.
                    const bool confidently_blank=n==0 && valid_steps>0 &&
                        model_crops[index].validWidth>=blank_veto_min_width && sample_tokens[0].confidence>=blank_veto_threshold;
                    if(ctx.opts.audit_blanks && n==0)audited_blanks.emplace_back(index,sample_tokens[0].confidence);
                    // One letter in another direction decides nothing, however clear.
                    const bool doubt=index>=repeats && n<2?false:n==0 ? !(ctx.opts.blank_veto && confidently_blank) :
                        low_word || minimum<.5F || mean<.95F || n*48.F/std::max(1,model_crops[index].validWidth)<.12F;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_doubt\",\"rerun\":%s,\"minimum\":%.6f,\"mean\":%.6f,\"tokens\":%d,\"valid_width\":%d,\"height\":%.4f}\n",doubt?"true":"false",minimum,mean,n,model_crops[index].validWidth,double(height(crops[index])));
                    if(doubt){
                        if(speculative)continue;
                        if(focus_squares && square_label(crops[index]) && words.size()==1 &&
                           words[0].text.size()==1 && words[0].confidence<minimum_reading_confidence)
                            weak_glyph[index]=words[0].text[0];
                        if(mode.retry_batched || parity.enabled())retry_order.push_back(index);
                        if(!mode.retry_batched || parity.enabled()){
                        if(ctx.cancelled())return false;
                        const auto retry_started=std::chrono::steady_clock::now();
                        constexpr auto serial=compact_retries::retry_spec(false,1);
                        const auto retry=p.recognizer.bind(serial.shape());
                        gpu::RectifyBatch(image,p.crops.get(),int(first+sample),1,retry.input,serial.input_width,p.stream.get(),mode.pack_labels);
                        enqueue_recognition(p.recognizer,2);++ctx.result.recognizer_calls;
                        const int rs=int(retry.output_shape[1]),rc=retry.classes;
                        // Separate host packet: preserve the remaining Small samples and audit identity.
                        std::vector<gpu::Token> retry_tokens(rs);int retry_count{};
                        gpu::DecodeBatch(retry.output,1,rs,rc,p.crops.get(),int(first+sample),serial.readout_width,p.ids.reserve(rs),p.scores.reserve(rs),p.tokens.reserve(rs),p.counts.reserve(1),p.stream.get(),mode.pack_labels,retry.compact_scores());
                        check(cudaMemcpyAsync(&retry_count,p.counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_count");
                        check(cudaMemcpyAsync(retry_tokens.data(),p.tokens.get(),rs*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_tokens");p.stream.wait();
                        if(ctx.timing)measure_inference(ctx.timing->medium_retry);
                        if(retry_count<0 || retry_count>rs)throw std::runtime_error("Invalid doubt retry tensor.");
                        words=decode_recognition_words(crops[index],std::span(retry_tokens.data(),size_t(retry_count)),recognition_steps(rs,serial.readout_width,model_crops[index].validWidth),p.dictionary,parent[index],cut_for(index));
                        parity.record_reference(index,std::span(retry_tokens).first(size_t(retry_count)));
                        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"doubt_retry\",\"ms\":%.6f}\n",elapsed_ms(retry_started));
                    }
                        }
                }
                if(speculative) {
                    auto& reading=early[index-crops.size()];
                    reading.words=std::move(words);reading.ready=true;
                }else if(ordered)decoded[index]=std::move(words);else publish_final(index,words);
            }
            if(p.cache.testing){
            // Test-only rolling identity of every qualified token in ordered batches;
            // both enabled and disabled controls execute the same CPU instrumentation.
            verified::Bytes token_identity;verified::append(token_identity,"OKUTOK01",8);verified::append(token_identity,p.cache.token_identity.data(),32);
            verified::u64(token_identity,samples);verified::u64(token_identity,steps);
            for(int sample=0;sample<samples;++sample){const int n=packet.counts[call.packed?call.slot_of[static_cast<size_t>(sample)]:sample];verified::u64(token_identity,n);verified::append(token_identity,call_tokens(call,sample,packet.tokens.data(),steps),size_t(n)*sizeof(gpu::Token));}
            p.cache.token_identity=verified::sha(token_identity);
            }
            if(cache_tokens && !reuse_rows && !recognizer_hit){
                if(ctx.cancelled())return false;
                packet.save(p.cache.recognizer,recognizer_key);
            }
            if(p.cache.enabled && !reuse_rows)p.cache.remember(recognizer_proof,recognizer_key);
        }
        return true;
    }

    // Tensor diagnostics run only after a private serial/batched comparison.
    // Share the process-wide probe budget across concurrent requests.
    void diagnose_retry(size_t index,const float* original) {
        constexpr auto reference=compact_retries::retry_spec(false);
        constexpr auto batch=reference.row_limit;
        constexpr auto sample_elements=reference.sample_elements();
        if(crops.size()<batch)return;
        static std::atomic<unsigned> diagnosed{};
        auto ticket=diagnosed.load();
        do {
            if(ticket>=ctx.opts.diagnosis_limit)return;
        } while(!diagnosed.compare_exchange_weak(ticket,ticket+1));
        DeviceBuffer<gpu::Quad> diagnostic_quads;DeviceBuffer<float> real_tensors;
        std::array<gpu::Quad,batch> q{};
        for(size_t j=0;j<q.size();++j)q[j]=crops[(index+j)%crops.size()];
        check(cudaMemcpyAsync(diagnostic_quads.reserve(q.size()),q.data(),sizeof(q),cudaMemcpyHostToDevice,p.stream.get()),"diagnostic_real_geometry");
        gpu::RectifyBatch(image,diagnostic_quads.get(),0,batch,real_tensors.reserve(batch*sample_elements),reference.input_width,p.stream.get());
        // Preserve the exact original crop tensor; never read image tensors to CPU.
        check(cudaMemcpyAsync(real_tensors.get(),original,sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_identical_sample");
        bool compact{};
        const auto infer=[&](int samples,bool duplicate){
            const auto b=p.recognizer.bind(reference.shape(samples));compact=b.compact_scores();
            for(int j=0;j<samples;++j)check(cudaMemcpyAsync(b.input+size_t(j)*sample_elements,real_tensors.get()+(duplicate?0:size_t(j)*sample_elements),sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_tensor_copy");
            p.recognizer.enqueue(p.stream.get());std::vector<float> probabilities(size_t(b.output_shape[1])*size_t(b.output_shape[2]));
            check(cudaMemcpyAsync(probabilities.data(),b.output,probabilities.size()*sizeof(float),cudaMemcpyDeviceToHost,p.stream.get()),"diagnostic_output_probabilities");p.stream.wait();return probabilities;
        };
        const auto alone=infer(1,false),copies=infer(batch,true),mixed=infer(batch,false);
        if(alone.size()!=copies.size() || alone.size()!=mixed.size())throw std::runtime_error("Diagnostic output shapes differ.");
        double duplicate_delta{},mixed_delta{};int duplicate_classes{},mixed_classes{};
        for(size_t j=0;j<alone.size();++j){
            if(!std::isfinite(alone[j]) || !std::isfinite(copies[j]) || !std::isfinite(mixed[j]))throw std::runtime_error("Nonfinite diagnostic output.");
            // The first compact score names a class. It is not a probability.
            if(compact && j%gpu::class_scores==0){duplicate_classes+=alone[j]!=copies[j];mixed_classes+=alone[j]!=mixed[j];continue;}
            duplicate_delta=std::max(duplicate_delta,std::abs(double(alone[j])-copies[j]));mixed_delta=std::max(mixed_delta,std::abs(double(alone[j])-mixed[j]));
        }
        std::fprintf(diagnostic_output(),"{\"event\":\"retry_tensor_diagnosis\",\"crop\":%zu,\"fallback\":%s,\"duplicate_max_abs\":%.9g,\"mixed_max_abs\":%.9g,\"identical_tensor\":true,\"other_real_crops\":%d,\"output_kind\":\"%s\"",index,fallback?"true":"false",duplicate_delta,mixed_delta,batch-1,compact?"best_class_and_space_probability":"post_softmax_probability");
        if(compact)std::fprintf(diagnostic_output(),",\"duplicate_changed_classes\":%d,\"mixed_changed_classes\":%d",duplicate_classes,mixed_classes);
        std::fprintf(diagnostic_output(),"}\n");
        if(ticket==0)std::fprintf(diagnostic_output(),"{\"event\":\"retry_engine_inspector\",\"medium_plan_sha256\":\"%s\",\"bf16_recipe\":%s,\"inspector\":%s}\n",p.recognizer.plan_digest().c_str(),p.recognizer.bf16()?"true":"false",p.recognizer.test_layer_information().c_str());
    }

    bool retry() {
        const bool retry_diagnose=ctx.opts.diagnosis_limit!=0;
        if(focus_squares)for(const auto i:retry_order)
            if(square_label(crops[i]))sampled[i]=sample_square_label(crops[i],true);
        RetryPlan plan;
        if(mode.packed_retries) {
            // Preserve the diagnostic that packs *all* Medium retries.
            plan.order=retry_order;
            std::vector<int> widths;
            for(const auto i:plan.order)widths.push_back(model_crops[i].validWidth);
            const bool dense=pack_policy.dense_crops && widths.size()>=size_t(pack_policy.dense_crops);
            plan.calls=plan_recognizer_calls(widths,0,widths.size(),true,pack_policy.gap,mode.retry_batch_limit,
                gpu::pack_width,pack_policy.row_crops,dense?gpu::pack_width:pack_policy.row_columns);
        }else if(mode.pack_labels){
            plan=plan_label_retries(retry_order,direct_tail,model_crops);
        }
        if(!plan.order.empty()) {
            // Only use rows left over after planning the real retries. A
            // speculative read never adds a call or affects retry grouping.
            if(!fallback)for(size_t i=0;i<early.size();++i) {
                if(early[i].ready)continue;
                const auto index=crops.size()+i;
                if(!append_independent_row(plan.calls.back(),model_crops[index].validWidth))break;
                plan.order.push_back(index);
            }
            std::vector<gpu::Quad> retry_quads;
            retry_quads.reserve(plan.order.size());
            for(const auto i:plan.order)retry_quads.push_back(model_crops[i]);
            if(ctx.cancelled())return false;
            p.uploads.copy(p.crops.get(),retry_quads,p.stream,"retry_packed_geometry");
            if(!dispatch(plan.calls,plan.order,retry_quads,true))return false;
            retry_order.clear();
            direct_tail={};
        }
        const bool pad_retry=mode.pad_retry;
        std::vector<size_t> short_order;
        if(!retry_order.empty() && mode.compact_retries)
            short_order=compact_retries::take_short(retry_order,[&](size_t i){return model_crops[i].validWidth;});
        // Score short crops first. Blank and borderline results join the ordinary
        // Medium pass, whether the first pass used cached or fresh tokens.
        for(const bool compact:{true,false}) {
            // Direct rows always use W1024, even if a tall crop is narrow.
            // Add them after compact rechecks, before the full-width cache lookup.
            if(!compact && !direct_tail.empty())
                retry_order.insert(retry_order.end(),direct_tail.begin(),direct_tail.end());
            auto& pending=compact?short_order:retry_order;
            if(pending.empty())continue;
            if(ctx.cancelled())return false;
            if(compact)p.compact_stats.rows+=pending.size();
            auto& model=compact?*p.compact_medium:p.recognizer;
            const auto spec=compact_retries::retry_spec(compact,mode.retry_batch_limit);
            const int row_limit=spec.row_limit;
            const int columns=spec.input_width;
            const int readout=spec.readout_width;
            const bool cache_retries=mode.reuse_regions && pad_retry;
            verified::RetryRows retry_rows;
            const auto decode_retry=[&](size_t index,std::span<const gpu::Token> span,int steps){
                const int valid=recognition_steps(steps,readout,model_crops[index].validWidth);
                // A parity-only batch must not replace the serial reading.
                return decode_recognition_words(crops[index],span,valid,p.dictionary,parent[index],
                                                mode.retry_batched?cut_for(index):nullptr);
            };
            const auto accept_retry=[&](size_t index,std::vector<Word> words) {
                if(compact && compact_retries::needs_full_width(words)) {
                    retry_order.push_back(index);
                    ++p.compact_stats.rechecks;
                } else decoded[index]=std::move(words);
            };
            if(cache_retries){
                // Each Medium retry fills an independent sample. Compact misses
                // into this plan's fixed shape, then publish in crop order.
                const auto shape=spec.shape();
                const auto binding=model.bind(shape);
                const int steps=int(binding.output_shape[1]);
                const verified::RecognitionIdentity retry_identity{model.plan_digest(),shape,steps,
                    binding.classes,readout,mode.pack_labels};
                auto descriptor=retry_identity.descriptor(p.cache.authority,
                    std::string(spec.cache_tag),1);
                if(!retry_rows.gather(p.cache,image,model_crops,pending,std::move(descriptor),
                    {p.host_tokens.reserve(steps),size_t(steps)},ctx.opts.test_bad_count,
                    [&](size_t index,std::span<const gpu::Token> sample_tokens){
                        accept_retry(index,decode_retry(index,sample_tokens,steps));
                        if(compact)++p.compact_stats.cache_hits;
                    },[&]{return ctx.cancelled();}))return false;
            }
            for(size_t first=0;first<pending.size();) {
                if(ctx.cancelled())return false;
                const int batch=static_cast<int>(std::min<size_t>(row_limit,pending.size()-first));
                const auto bind=[&](int rows) {
                    const bool full=!compact && row_limit==gpu::recognition_batch;
                    return model.bind(spec.shape(!pad_retry?rows:full?batch_rows(model,rows):row_limit));
                };
                auto binding=bind(batch);
                const int steps=int(binding.output_shape[1]),classes=binding.classes;

                // Queue up to four fixed calls on the same stream. Each
                // decode owns a distinct slice of the existing token buffer. Only
                // the metadata transfer and wait span multiple calls.
                constexpr int max_group=4*gpu::recognition_batch;
                static_assert(max_group<=gpu::pack_capacity && max_group%compact_retries::batch==0);
                const bool combine=pad_retry && !parity.enabled() && size_t(steps)*max_group<=gpu::recognition_batch*gpu::pack_width;
                const int count=static_cast<int>(std::min<size_t>(combine?max_group:batch,pending.size()-first));
                std::array<gpu::Quad,max_group> retry_quads;
                for(int i=0;i<count;++i)retry_quads[i]=model_crops[pending[first+i]];
                const auto slots=size_t(count)*steps;
                const TokenPacket retry_packet{{p.host_counts.reserve(count),size_t(count)},{p.host_tokens.reserve(slots),slots}};
                DeviceBuffer<float> diagnostic_inputs;
                const auto sample_elements=spec.sample_elements();
                auto* device_tokens=p.tokens.reserve(slots);
                auto* device_counts=p.counts.reserve(count);
                if(cache_retries)check(cudaMemsetAsync(device_tokens,0,retry_packet.tokens.size_bytes(),p.stream.get()),"retry_clear_tokens");
                p.uploads.copy(p.crops.get(),std::span(retry_quads).first(count),p.stream,"retry_batch_geometry");
                for(int offset=0;offset<count;offset+=row_limit) {
                    if(offset && ctx.cancelled()){p.stream.wait();return false;}
                    const int rows=std::min(row_limit,count-offset);
                    if(offset)binding=bind(rows);
                    const int bind_rows=static_cast<int>(binding.output_shape[0]);
                    gpu::RectifyBatch(image,p.crops.get(),offset,rows,binding.input,columns,p.stream.get(),mode.pack_labels);
                    if(bind_rows>rows)check(cudaMemsetAsync(binding.input+rows*sample_elements,0,(bind_rows-rows)*sample_elements*sizeof(float),p.stream.get()),"retry_pad_rows");
                    check(cudaGetLastError(),"retry_batch_rectify");
                    if(retry_diagnose)check(cudaMemcpyAsync(diagnostic_inputs.reserve(rows*sample_elements),binding.input,rows*sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_save_crop_tensors");
                    if(!compact)report_batch(model,rows,bind_rows);
                    enqueue_recognition(model,(pad_retry || first+row_limit<pending.size())?2:0,
                          static_cast<size_t>(offset/row_limit));
                    ++ctx.result.recognizer_calls;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_call\",\"samples\":%d,\"width\":%d}\n",rows,columns);
                    gpu::DecodeBatch(binding.output,rows,steps,classes,p.crops.get(),offset,readout,p.ids.reserve(slots),p.scores.reserve(slots),device_tokens+size_t(offset)*steps,device_counts+offset,p.stream.get(),mode.pack_labels,binding.compact_scores());
                    check(cudaGetLastError(),"retry_batch_decode");
                }
                check(cudaMemcpyAsync(retry_packet.counts.data(),device_counts,retry_packet.counts.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_counts");
                check(cudaMemcpyAsync(retry_packet.tokens.data(),device_tokens,retry_packet.tokens.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_tokens");
                p.stream.wait();
                if(ctx.timing)for(int offset=0;offset<count;offset+=row_limit) {
                    // Retry rows precede direct rows even after cache hits.
                    // Attribute each shared call exactly once, to retries.
                    const bool retry=compact || small_at(pending,first+offset);
                    measure_inference(retry?ctx.timing->medium_retry:ctx.timing->medium_recognition,
                                      static_cast<size_t>(offset/row_limit));
                }
                for(int i=0;i<count;++i){
                    const auto index=pending[first+i];
                    const auto span=retry_packet.sample(i,steps);
                    if(cache_retries)retry_rows.save(p.cache,first+i,retry_packet,i,steps);
                    auto words=decode_retry(index,span,steps);
                    if(parity.enabled()) {
                        const auto compared=parity.compare(diagnostic_output(),index,fallback,crops[index],decoded[index],words,span);
                        if(retry_diagnose && compared.needs_tensor_diagnosis())
                            diagnose_retry(index,diagnostic_inputs.get()+size_t(i)*sample_elements);
                    }
                    if(mode.retry_batched)accept_retry(index,std::move(words));
                }
                first+=count;
            }
        }
        return true;
    }

public:
    RecognitionBatch(AnalyzeContext& request,const std::vector<gpu::Quad>& windows,
                     std::span<const unsigned> parents,std::vector<FlatReading>& speculative,
                     const Publish& output,size_t first,ReadingPass kind,bool reuse,size_t first_repeat)
        :ctx(request),crops(windows),parent(parents),early(speculative),publish(output),
         begin(first),pass(kind),regional_reuse(reuse),repeats(first_repeat) {}
    // model_crops may alias our own sampled vector.
    RecognitionBatch(const RecognitionBatch&)=delete;
    RecognitionBatch& operator=(const RecognitionBatch&)=delete;

    void run() {
        if(mode.pack_labels) {
            sampled=crops;
            for(size_t i=begin;i<sampled.size();++i) {
                if(focus_squares && square_label(crops[i]))sampled[i]=sample_square_label(crops[i],false);
                else sample_short_label(sampled[i]);
            }
        }
        if(focus_squares)weak_glyph.resize(crops.size());
        if(ordered)decoded.resize(crops.size());
        std::vector<gpu::Quad> sorted;
        auto schedule=plan_recognition(crops,model_crops,begin,mode,pack_policy);
        const auto& order=schedule.order;
        const auto& calls=schedule.calls;
        if(diagnostic_trace)for(size_t position=begin;position<crops.size();++position)
            std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_crop\",\"small\":%s,\"fallback\":%s,\"valid_width\":%d}\n",small_at(order,position)?"true":"false",fallback?"true":"false",model_crops[ordered?order[position]:position].validWidth);
        // Reuse empty rows of full-width retry batches. Preserve standalone
        // calls when diagnostics need the original per-call token identity.
        if(!fallback && mode.share_medium && mode.pack_labels && !pack_policy.small_runs &&
           (!pack_policy.dense_crops || pack_policy.dense_crops>=gpu::recognition_batch) &&
           ctx.seam_choices.empty() && schedule.spare_small_call) {
            for(const auto& flat:ctx.flat_fallbacks)if(flat.recognition_retry) {
                if(sampled.size()>=maximum_words)break;
                const auto pieces=windows(flat.quad);
                if(pieces.size()!=1)continue;
                auto model=pieces.front();
                if(!(height(model)>0) || !gpu::WholeWindow(model) || model.ribbon.valid || model.ribbon.unsupported ||
                   !small_recognition_crop(model))continue;
                sample_short_label(model);
                if(!schedule.append_speculative(sampled.size(),model.validWidth))break;
                sampled.push_back(model);
                early.push_back({pieces.front(),{},false});
            }
        }
        if(ordered && !std::is_sorted(order.begin()+begin,order.end())) {
            sorted.reserve(order.size());
            for(const auto i:order)sorted.push_back(model_crops[i]);
        }
        const auto& geometry=sorted.empty()?model_crops:sorted;
        // Call indices are absolute. A fallback needs only its own appended tail.
        p.uploads.copy(p.crops.reserve(geometry.size())+begin,std::span(geometry).subspan(begin),p.stream,"upload_recognition_geometry");
        if(!dispatch(calls,order,geometry,false))return;
        const auto original_retries=retry_order.size();
        if(original_retries && !retry())return;
        parity.report(diagnostic_output(),crops.size()-begin,original_retries,mode.retry_batch_limit);
        for(const auto& [index,score]:audited_blanks) {
            const auto& crop=crops[index];
            const auto box=bounds(crop.xy);
            std::fprintf(diagnostic_output(),"{\"event\":\"blank_retry_audit\",\"score\":%.9g,\"words\":%zu,\"width\":%d,\"height\":%.9g,\"box\":[%.9g,%.9g,%.9g,%.9g]}\n",
                score,decoded[index].size(),crop.validWidth,double(height(crop)),box.left,box.top,box.right,box.bottom);
        }
        if(ordered)for(size_t index=begin;index<crops.size();++index) {
            auto& words=decoded[index];
            if(focus_squares && conflicting_glyph(weak_glyph[index],words))continue;
            publish_final(index,words);
        }
    }
};

void Pipeline::Impl::run_recognition_stage(AnalyzeContext& ctx, bool regional_reuse) {
    const auto masks = ctx.masks;
    const auto& observe = ctx.observe;
    const auto& detect = ctx.detect;
    auto& result = ctx.result;
    auto& candidates = ctx.candidates;
    auto& flat_fallbacks = ctx.flat_fallbacks;
    auto& fallback_index = ctx.fallback_index;
    auto& unsupported = ctx.unsupported;
    auto& cut_unsupported = ctx.cut_unsupported;
    auto& retry_sources = ctx.retry_sources;
    const auto& seam_choices = ctx.seam_choices;
    const bool diagnostic_trace = ctx.opts.diagnostic_trace;
    const auto cancelled = [&]() { return ctx.cancelled(); };
    const auto mark = [&](double PipelineTiming::* field) { ctx.mark(field); };

    if(regional_reuse) {
        for(auto& candidate:candidates)ctx.p.cache.frames.settle(candidate.quad);
        for(auto& candidate:flat_fallbacks)ctx.p.cache.frames.settle(candidate.quad);
    }
    std::vector<gpu::Quad> crops;std::vector<unsigned> parent;
    for(size_t i=0;i<candidates.size();++i)for(const auto& part:windows(candidates[i].quad)) {
        if(crops.size()>=maximum_words)throw std::length_error("Recognition windows exceed the finite prototype bound.");
        crops.push_back(part);parent.push_back(static_cast<unsigned>(i));
    }
    const auto primary_count=crops.size();
    const auto orient=[&](size_t source,const gpu::Quad& frame) {
        crops[source]=frame;
        candidates[parent[source]].quad=frame;
    };
    // Other directions of a crop, read in the same batch. See publish.
    std::vector<size_t> turned;
    for(size_t i=0;i<primary_count && crops.size()<maximum_words;++i) {
        const auto also_read=[&](const gpu::Quad& frame) {
            if(crops.size()==maximum_words)return;
            turned.push_back(i);
            crops.push_back(frame);
            parent.push_back(parent[i]);
        };
        const auto original=crops[i];
        if(const auto upright=lone_glyph_frame(original)) {
            orient(i,*upright);
            also_read(original);
        }
        if(const auto opposite=opposite_vertical(original))also_read(*opposite);
    }
    // Supplemental reads never change the grouping of the first batch.
    // Run them through Medium only after the ordinary retries have settled.
    const size_t extra_begin=crops.size();
    RecognitionTrials trials;
    RecognitionTrials::Hints column_hints;
    std::vector<size_t> inverted;
    Index word_index;size_t text_bytes=0;
    std::vector<std::vector<Word>> staged_words(primary_count);
    const auto consume=[&](size_t index,std::vector<Word>& words,bool fallback) {
            for(auto& word:words) {
                text_bytes+=word.text.size();if(text_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
                if(overlaps_privacy(word,masks))continue;
                if(fallback) {
                    // Recognition alone recovers reading. A separate complete
                    // source-ink fit below may qualify the original rectangle.
                    word.reading_fallback=true;word.geometry_valid=false;
                }
                if(observe)observe(word,crops[index],fallback);
                if(word.confidence<minimum_reading_confidence)++result.low_confidence;
                collect_word(result.words,word_index,std::move(word),fallback);
            }
    };
    size_t staged_bytes{};
    const auto publish=[&](size_t index,std::vector<Word>& words,ReadingPass pass) {
        if(pass==ReadingPass::supplemental) {
            trials.record(index-extra_begin,std::move(words));
            return;
        }
        if(pass==ReadingPass::fallback){consume(index,words,true);return;}
        if(index>=primary_count) {
            const auto first=turned[index-primary_count];
            // Even when the reading is too weak to publish, a top-down
            // pass can break ties between two strong column samples.
            if(stack_frame(crops[first])) {
                const auto& top_down=crops[index].xy[3]>crops[index].xy[1]?words:staged_words[first];
                if(auto hint=stack_hint(top_down);hint.size()>=trial_policy::minimum_cells)column_hints.emplace(first,std::move(hint));
            }
            const bool upright=orientation::near_horizontal_right(crops[first].xy);
            if(!(upright?prefer_turned(staged_words[first],words):prefer_opposite_vertical(staged_words[first],words)))return;
            for(const auto& word:staged_words[first])staged_bytes-=word.text.size();
            orient(first,crops[index]);
            index=first;
        }
        for(const auto& word:words) {
            staged_bytes+=word.text.size();
            if(staged_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
        }
        staged_words[index]=std::move(words);
    };
    std::vector<FlatReading> early;
    const auto recognize=[&](size_t begin,ReadingPass pass) {
        RecognitionBatch<decltype(publish)>{ctx,crops,parent,early,publish,begin,pass,regional_reuse,
            pass==ReadingPass::primary?primary_count:std::numeric_limits<size_t>::max()}.run();
    };
    mark(&PipelineTiming::detection_ms);
    recognize(0,ReadingPass::primary);
    if(cancelled())return;
    trials=RecognitionTrials::prepare(std::span(crops).first(primary_count),staged_words,column_hints,
                                      maximum_words-extra_begin,[&](size_t i) {
        const auto& candidate=candidates[parent[i]];
        return !candidate.seam_group && !candidate.clipped;
    });
    for(const auto& sample:trials.samples()) {
        crops.push_back(sample.frame);
        parent.push_back(parent[sample.source]);
    }
    if(!trials.samples().empty()) {
        recognize(extra_begin,ReadingPass::supplemental);
        if(cancelled())return;
        trials.apply(staged_words,[&](const Word& w){return overlaps_privacy(w,masks);},
                     [&](size_t source,const gpu::Quad& frame) {
            orient(source,frame);
            inverted.push_back(parent[source]);
        });
    }
    crops.resize(primary_count);
    parent.resize(primary_count);
    mark(&PipelineTiming::primary_ms);
    if(cancelled())return;
    std::vector<bool> use_window(seam_choices.size(),true);
    if(!seam_choices.empty()) {
        struct ReadingPair {std::vector<const Word*> tile,window;};
        std::vector<ReadingPair> readings(seam_choices.size());
        for(size_t index=0;index<staged_words.size();++index) {
            const auto& candidate=candidates[parent[index]];
            if(!candidate.seam_group)continue;
            auto& group=readings[candidate.seam_group-1];
            auto& arm=candidate.seam_window?group.window:group.tile;
            for(const auto& word:staged_words[index])
                if(!overlaps_privacy(word,masks))arm.push_back(&word);
        }
        for(size_t group=0;group<readings.size();++group) {
            use_window[group]=seam_window_keeps_reading(readings[group].tile,readings[group].window);
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"seam_reading_choice\",\"window\":%s,\"tile_words\":%zu,\"window_words\":%zu}\n",
                use_window[group]?"true":"false",readings[group].tile.size(),readings[group].window.size());
        }
    }
    const auto seam_candidate_active=[&](const Candidate& candidate) {
        return !candidate.seam_group || candidate.seam_window==use_window[candidate.seam_group-1];
    };
    if(!staged_words.empty()) {
        for(size_t index=0;index<staged_words.size();++index)
            if(seam_candidate_active(candidates[parent[index]]))consume(index,staged_words[index],false);
        staged_words.clear();
        prune_replaced_fallbacks(flat_fallbacks,fallback_index,unsupported,cut_unsupported,seam_choices,use_window);
    }
    Index adjacent;
    for(size_t i=0;i<candidates.size();++i) {
        if(cancelled())return;
        if(!seam_candidate_active(candidates[i]))continue;
        if(detect)detect(candidates[i].quad,true,candidates[i].edge);
        const auto box=bounds(candidates[i].quad.xy);const auto margin=(box.bottom-box.top)*.1F;
        for(const auto j:adjacent.nearby({box.left-margin,box.top,box.right+margin,box.bottom}))if(split_stylized_line(candidates[i],candidates[j])) {
            const auto& anchor=width(candidates[i].quad)>=width(candidates[j].quad)?candidates[i]:candidates[j];
            const auto& other=(&anchor==&candidates[i])?candidates[j]:candidates[i];
            collect(flat_fallbacks,fallback_index,{union_frame(anchor.quad,other.quad),false,true,true});
        }
        adjacent.add(box,i);
    }
    veto_unsupported_geometry(result.words,unsupported);
    const auto primary_crops=crops.size();
    for(auto flat:flat_fallbacks) {
        if(!flat.recognition_retry)continue;
        for(const auto id:inverted) {
            const auto& other=candidates[id];
            if(!seam_candidate_active(other) || !flat_retry::same_reversed_line(flat.quad,other.quad))continue;
            if(auto reversed=reversed_crop(flat.quad))flat.quad=*reversed;
            break;
        }
        if(!flat_retry::needed(flat,result.words,retry_sources))continue;
        const auto line=static_cast<unsigned>(candidates.size());
        if(candidates.size()>=maximum_candidates)throw std::length_error("Flat recognition fallback exceeds its region bound.");
        candidates.push_back(flat);++result.flat_fallback_regions;
        for(const auto& part:windows(flat.quad)) {
            if(crops.size()>=maximum_words)throw std::length_error("Flat recognition fallback exceeds its crop bound.");
            crops.push_back(part);parent.push_back(line);++result.flat_fallback_crops;
        }
    }
    if(crops.size()!=primary_crops) {
        // The real coverage, seam and merge decisions above still control
        // eligibility. Only replace a fully matched standalone fallback
        // batch. A different crop or pending retry follows the normal path.
        std::vector<size_t> found;
        if(crops.size()-primary_crops<=early.size()) {
            for(size_t i=primary_crops;i<crops.size();++i) {
                const auto match=std::find_if(early.begin(),early.end(),[&](const FlatReading& reading) {
                    return reading.matches(crops[i]);
                });
                if(match==early.end())break;
                found.push_back(match-early.begin());
            }
        }
        if(found.size()!=crops.size()-primary_crops)recognize(primary_crops,ReadingPass::fallback);
        else for(size_t i=0;i<found.size();++i) {
            auto words=early[found[i]].words;
            for(auto& word:words)word.line=parent[primary_crops+i];
            consume(primary_crops+i,words,true);
        }
    }
    if(cancelled())return;
    suppress_duplicate_words(result.words,candidates,std::move(word_index));
    veto_unsupported_geometry(result.words,unsupported);
    mark(&PipelineTiming::fallback_ms);
}

} // namespace okuread::prototype
