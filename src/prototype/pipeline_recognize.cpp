// Recognition stage: primary & fallback word recognition, Small/Medium packed
// batching, doubt retries, seam-choice resolution, and duplicate suppression.
#include "pipeline_internal.hpp"

#include "verified_recognition.hpp"
#include "stack_fragments.hpp"

namespace okuread::prototype {

namespace {
using verified::TokenPacket;
using verified::describe_crop;

struct RetryProof {
    verified::Digest key{};
    bool valid{};
};

}

void Pipeline::Impl::run_recognition_stage(AnalyzeContext& ctx, bool regional_reuse) {
    auto& p = ctx.p;
    const auto& authority = ctx.authority;
    const auto& image = ctx.image;
    const auto masks = ctx.masks;
    const auto& cancel = ctx.cancel;
    const auto& progress = ctx.progress;
    const auto& observe = ctx.observe;
    const auto& detect = ctx.detect;
    auto* timing = ctx.timing;
    const auto started = ctx.started;
    auto& gpu_timing = ctx.gpu_timing;
    auto& result = ctx.result;
    auto& candidates = ctx.candidates;
    auto& flat_fallbacks = ctx.flat_fallbacks;
    auto& fallback_index = ctx.fallback_index;
    auto& unsupported = ctx.unsupported;
    auto& cut_unsupported = ctx.cut_unsupported;
    auto& retry_sources = ctx.retry_sources;
    const auto& seam_choices = ctx.seam_choices;
    const bool ahead = ctx.ahead;
    const bool diagnostic_trace = ctx.opts.diagnostic_trace;
    const bool fast_detector_post = ctx.opts.fast_detector_post;
    const bool blank_veto = ctx.opts.blank_veto;
    const bool audit_blanks = ctx.opts.audit_blanks;
    const auto cancelled = [&]() { return ctx.cancelled(); };
    const auto mark = [&](double PipelineTiming::* field) { ctx.mark(field); };

    // Profile only the enqueue interval. Reuse detector events after detection
    // and read them after the existing token wait. A grouped retry needs one
    // distinct event pair per call, even for its partially filled last batch.
    const auto enqueue_recognition=[&](Engine& model,unsigned upcoming,size_t slot=0) {
        if(timing)check(cudaEventRecord(gpu_timing.events.at(2*slot),p.stream.get()),"recognition_begin");
        model.enqueue(p.stream.get(),upcoming);
        if(timing)check(cudaEventRecord(gpu_timing.events.at(2*slot+1),p.stream.get()),"recognition_end");
    };
    const auto measure_inference=[&](PipelineTiming::Inference& stats,size_t slot=0) {
        float ms{};
        check(cudaEventElapsedTime(&ms,gpu_timing.events.at(2*slot),gpu_timing.events.at(2*slot+1)),
              "recognition_elapsed");
        stats.gpu_ms+=ms;
        ++stats.calls;
    };

    std::vector<gpu::Quad> crops;std::vector<unsigned> parent;
    for(size_t i=0;i<candidates.size();++i)for(const auto& part:windows(candidates[i].quad)) {
        if(crops.size()>=maximum_words)throw std::length_error("Recognition windows exceed the finite prototype bound.");
        crops.push_back(part);parent.push_back(static_cast<unsigned>(i));
    }
    const auto primary_count=crops.size();
    std::vector<size_t> vertical;
    for(size_t i=0;i<primary_count && crops.size()<maximum_words;++i) {
        if(auto opposite=opposite_vertical(crops[i])) {
            vertical.push_back(i);
            crops.push_back(*opposite);
            parent.push_back(parent[i]);
        }
    }
    // Supplemental reads never change the grouping of the first batch.
    // Run them through Medium only after the ordinary retries have settled.
    const size_t extra_begin=crops.size();
    enum class Trial { stack, tracking, inverted, fragments, spacing };
    struct Alternative { size_t first;Trial kind;std::optional<Word> reading;bool ambiguous{};size_t column{}; };
    std::vector<Alternative> alternatives;
    std::map<size_t,std::string> column_hints;
    std::vector<size_t> inverted;
    std::vector<size_t> trial;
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
                if(word.confidence<.8F)++result.low_confidence;
                collect_word(result.words,word_index,std::move(word),fallback);
            }
    };
    size_t staged_bytes{};
    const auto publish=[&](size_t index,std::vector<Word>& words,bool fallback) {
        if(!fallback && index>=extra_begin) {
            auto& choice=alternatives[trial[index-extra_begin]];
            if(choice.kind==Trial::spacing) {
                auto& original=staged_words[choice.first];
                if(confirm_caption_spacing(original,words))original=std::move(words);
                return;
            }
            if(choice.kind==Trial::inverted) {
                auto& original=staged_words[choice.first];
                if(prefer_inverted(original,words)) {
                    crops[choice.first]=crops[index];
                    candidates[parent[choice.first]].quad=crops[index];
                    inverted.push_back(parent[choice.first]);
                    original=std::move(words);
                }
                return;
            }
            if(choice.kind==Trial::tracking) {
                group_tracked_letters(crops[index],words);
                auto& original=staged_words[choice.first];
                if(confirm_tracking(original,words)) {
                    for(auto& w:words)w.tracked_letters=true;
                    original=std::move(words);
                }
                return;
            }
            if(auto reading=stack_reading(crops[index],words)) {
                const auto hint=column_hints.find(choice.first);
                if(hint!=column_hints.end() && hint->second==reading->text) {
                    choice.reading=std::move(reading);
                    choice.ambiguous=false;
                } else if(!choice.reading)choice.reading=std::move(reading);
                else if(choice.reading->text!=reading->text &&
                        (hint==column_hints.end() || hint->second!=choice.reading->text))choice.ambiguous=true;
            }
            return;
        }
        if(fallback){consume(index,words,true);return;}
        if(index>=primary_count) {
            const auto first=vertical[index-primary_count];
            // Even when the reading is too weak to publish, a top-down
            // pass can break ties between two strong column samples.
            if(stack_frame(crops[first])) {
                const auto& top_down=crops[index].xy[3]>crops[index].xy[1]?words:staged_words[first];
                if(auto hint=stack_hint(top_down);hint.size()>=3)column_hints.emplace(first,std::move(hint));
            }
            if(!prefer_opposite_vertical(staged_words[first],words))return;
            for(const auto& word:staged_words[first])staged_bytes-=word.text.size();
            crops[first]=crops[index];
            candidates[parent[first]].quad=crops[first];
            index=first;
        }
        for(const auto& word:words) {
            staged_bytes+=word.text.size();
            if(staged_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
        }
        staged_words[index]=std::move(words);
    };
    std::vector<FlatReading> early;
    const auto recognize=[&](size_t begin,bool fallback,bool supplemental=false) {
    std::vector<WindowCuts> cuts;
    const auto cut_for=[&](size_t i)->WindowCuts* {
        if(i>=crops.size() || !(crops[i].internalEdges&3))return nullptr;
        if(cuts.empty())cuts.resize(crops.size()-begin);
        return &cuts[i-begin];
    };
    // Both direct and routed calls publish in source order after retries.
    const auto publish_final=[&](size_t index,std::vector<Word>& words) {
        if(!cuts.empty() && (crops[index].internalEdges&1)) {
            const size_t count=index-begin+1;
            if(auto joined=recover_cut_word(std::span(crops).subspan(begin,count),std::span(cuts).first(count),
                                            std::span(parent).subspan(begin,count),p.dictionary))
                words.insert(words.begin(),std::move(*joined));
        }
        publish(index,words,fallback);
    };
    const bool routed=bool(p.small_recognizer) && !supplemental;
    const bool buckets=p.cache.testing && verified::flag(L"OKUREAD_TEST_RECOGNIZER_BUCKETS");
    if(buckets && (p.cache.enabled || ahead))throw std::runtime_error("Bucket experiment requires fresh serial inference.");
    const bool ordered=buckets || routed;
    std::vector<size_t> order(ordered?crops.size():0);std::iota(order.begin(),order.end(),0);
    const auto small_for=[&](size_t i){return routed && height(crops[i])<=48;};
    if(routed)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return small_for(a)>small_for(b);});
    const auto width_for=[&](size_t i){return crops[i].validWidth<=256?256:crops[i].validWidth<=512?512:1024;};
    if(buckets)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return width_for(a)<width_for(b);});
    const auto retry_policy=retry_batch_policy();
    const bool retry_batched=retry_policy>1;
    const int retry_batch_limit=retry_batched?static_cast<int>(retry_policy):8;
    const bool retry_parity=verified::flag(L"OKUREAD_TEST_RETRY_PARITY");
    const bool retry_diagnose=retry_parity && verified::flag(L"OKUREAD_TEST_RETRY_DIAGNOSE");
    unsigned diagnosis_limit=20;
    if(retry_diagnose){
        wchar_t value[16]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_RETRY_DIAG_LIMIT",value,16);
        if(n){
            if(n>=16)throw std::invalid_argument("Private diagnosis limit is invalid.");
            const std::wstring text(value,n);size_t used{};const auto limit=std::stoul(text,&used);
            if(used!=text.size() || text.find_first_not_of(L"0123456789")!=text.npos || limit<1 || limit>20)throw std::invalid_argument("Private diagnosis limit is invalid.");
            diagnosis_limit=static_cast<unsigned>(limit);
        }
    }
    // Small and short Medium retries can share columns within W1024.
    // Direct Medium crops keep a whole row outside private experiments.
    const auto& pack_policy=ctx.opts.pack;const int pack_gap=pack_policy.gap;
    const bool packed=pack_gap>=0 && !buckets && !ahead;
    // Bind the canonical full recognition batch (N=8, W=1024) for partial
    // trailing groups so both recognizers keep one steady CUDA graph without
    // extra contexts or VRAM. Unused rows are zeroed on GPU before inference
    // and never decoded. Private switch OKUREAD_TEST_REC_UNPADDED=1 restores
    // exact-row binding for same-binary A/B comparison.
    const bool fixed_batch=!verified::flag(L"OKUREAD_TEST_REC_UNPADDED") && !buckets && !ahead;
    const bool fixed_retries=fixed_batch && retry_batched && retry_batch_limit==gpu::recognition_batch;
    const bool pack_labels=routed && packed && pack_policy.compact_labels && fixed_retries &&
        !p.compact_medium && !retry_parity && !audit_blanks && !ctx.opts.probability_evidence;
    // The geometry uploaded to either recognizer must match its cache
    // descriptor. Keep the unmodified source windows for word projection.
    std::vector<gpu::Quad> sampled,sorted;
    const bool focus_squares=pack_labels && square_label_group(std::span(crops).subspan(begin));
    std::vector<char> weak_glyph(focus_squares?crops.size():0);
    if(pack_labels) {
        sampled=crops;
        for(size_t i=begin;i<sampled.size();++i) {
            if(focus_squares && square_label(crops[i]))sampled[i]=sample_square_label(crops[i],false);
            else sample_short_label(sampled[i]);
        }
    }
    const auto& model_crops=pack_labels?sampled:crops;
    std::vector<std::vector<Word>> decoded(ordered?crops.size():0);
    std::vector<std::pair<size_t,float>> audited_blanks;
    std::vector<size_t> retry_order;std::map<size_t,std::vector<gpu::Token>> retry_reference;
    struct RecSlot {size_t first{};bool ready{};Impl::RecognizerPacket* packet{};};
    std::array<RecSlot,4> rec_slots;
    if(ahead)for(size_t i=0;i<rec_slots.size();++i)rec_slots[i].packet=p.ahead_host_recognition[i].get();

    const bool reuse_regions=regional_reuse && routed && fixed_batch && !retry_parity &&
        !diagnostic_trace && !audit_blanks && !ctx.opts.probability_evidence;
    std::vector<int> valid_widths(crops.size());
    for(size_t position=begin;position<crops.size();++position)valid_widths[position]=model_crops[ordered?order[position]:position].validWidth;
    std::vector<RecognizerCall> calls;
    for(size_t run=begin;run<crops.size();) {
        size_t end=run+1;
        while(end<crops.size() && (!routed || small_for(order[end])==small_for(order[run])) && (!buckets || width_for(order[end])==width_for(order[run])))++end;
        const bool dense_run=pack_policy.dense_crops && end-run>=static_cast<size_t>(pack_policy.dense_crops);
        const bool small_run=routed && small_for(order[run]);
        const auto labels=packed && small_run && pack_policy.compact_labels
            ?label_packing(std::span(valid_widths).subspan(run,end-run)):LabelPacking{};
        const bool pack_run=packed && (pack_policy.medium || (small_run && (dense_run || labels.columns || pack_policy.small_runs)));
        const int row_columns=dense_run?gpu::pack_width:labels.columns?labels.columns:pack_policy.row_columns;
        const int gap=labels.columns?labels.gap:std::max(0,pack_gap);
        auto part=plan_recognizer_calls(valid_widths,run,end,pack_run,gap,buckets?32:gpu::recognition_batch,
            buckets?width_for(order[run]):gpu::pack_width,pack_policy.row_crops,row_columns);
        calls.insert(calls.end(),part.begin(),part.end());run=end;
    }
    if(diagnostic_trace)for(size_t position=begin;position<crops.size();++position)
        std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_crop\",\"small\":%s,\"fallback\":%s,\"valid_width\":%d}\n",routed && small_for(order[position])?"true":"false",fallback?"true":"false",valid_widths[position]);
    // Reuse empty rows of full-width retry batches. Preserve standalone
    // calls when diagnostics need the original per-call token identity.
    const bool share_medium=routed && fixed_retries && !pack_policy.medium && !retry_parity &&
        !p.cache.testing && !diagnostic_trace && !audit_blanks && !ctx.opts.probability_evidence;
    if(!fallback && share_medium && pack_labels && !pack_policy.small_runs &&
       (!pack_policy.dense_crops || pack_policy.dense_crops>=gpu::recognition_batch) &&
       seam_choices.empty() && !calls.empty()) {
        auto at=std::find_if(calls.begin(),calls.end(),[&](const auto& call){return !small_for(order[call.first]);});
        if(at!=calls.begin() && (at-1)->packed && (at-1)->rows()<gpu::recognition_batch) {
            auto& last=*(at-1);
            // The final Small call is followed only by unpacked direct
            // Medium calls. Insert row geometry before that tail and move
            // its start. Its source indices and full-width rows stay intact.
            for(const auto& flat:flat_fallbacks)if(flat.recognition_retry) {
                if(last.rows()>=gpu::recognition_batch || sampled.size()>=maximum_words)break;
                const auto pieces=windows(flat.quad);
                if(pieces.size()!=1)continue;
                auto model=pieces.front();
                if(!(height(model)>0) || model.internalEdges || model.ribbon.valid || model.ribbon.unsupported || height(model)>48)continue;
                sample_short_label(model);
                if(!append_independent_row(last,model.validWidth))break;
                const auto pos=last.first+last.count-1;
                order.insert(order.begin()+pos,sampled.size());
                sampled.push_back(model);
                early.push_back({pieces.front(),{},false});
            }
            for(auto it=at;it!=calls.end();++it)it->first+=early.size();
        }
    }
    if(ordered && !std::is_sorted(order.begin()+begin,order.end())) {
        sorted.reserve(order.size());
        for(const auto i:order)sorted.push_back(model_crops[i]);
    }
    const auto& geometry=sorted.empty()?model_crops:sorted;
    // Call indices are absolute. A fallback needs only its own appended tail.
    if(geometry.size()>begin)check(cudaMemcpyAsync(p.crops.reserve(geometry.size())+begin,geometry.data()+begin,
        (geometry.size()-begin)*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_recognition_geometry");
    std::span<const size_t> direct_tail;
    size_t text_differences{},confidence_failures{};double maximum_confidence_delta{},maximum_word_delta{},maximum_token_delta{};
    const auto quoted=[](const std::vector<Word>& words){
        std::string text(1,char(34));bool first=true;
        for(const auto& word:words){if(!first)text+=' ';first=false;for(unsigned char c:word.text){if(c==34 || c==92)text+=char(92);if(c<32)text+=std::format("{}u{:04x}",char(92),unsigned(c));else text+=char(c);}}
        return text+char(34);
    };
    // Compare a batched retry with its batch-one reference (private parity only).
    const auto compare_parity=[&](size_t index,const std::vector<Word>& words,std::span<const gpu::Token> span){
        const auto& one=decoded[index];bool same=one.size()==words.size();double delta{};
        for(size_t j=0;j<std::min(one.size(),words.size());++j){same=same && one[j].text==words[j].text;delta=std::max(delta,std::abs(double(one[j].confidence)-words[j].confidence));}
        const auto word_delta=delta;double token_delta{};
        const auto& reference=retry_reference.at(index);bool aligned=reference.size()==span.size();
        for(size_t j=0;j<std::min(reference.size(),span.size());++j){aligned=aligned && reference[j].id==span[j].id;if(aligned)token_delta=std::max(token_delta,std::abs(double(reference[j].confidence)-span[j].confidence));}
        maximum_word_delta=std::max(maximum_word_delta,word_delta);maximum_token_delta=std::max(maximum_token_delta,token_delta);delta=std::max(word_delta,token_delta);
        maximum_confidence_delta=std::max(maximum_confidence_delta,delta);text_differences+=!same;confidence_failures+=delta>1e-3;
        if(!same || delta>1e-3){
            std::fprintf(diagnostic_output(),"{\"event\":\"retry_parity_difference\",\"crop\":%zu,\"fallback\":%s,\"text_equal\":%s,\"confidence_delta\":%.9f,\"word_confidence_delta\":%.9f,\"token_confidence_delta\":%.9f,\"tokens_aligned\":%s,\"box\":[",index,fallback?"true":"false",same?"true":"false",delta,word_delta,token_delta,aligned?"true":"false");
            for(unsigned k=0;k<8;++k)std::fprintf(diagnostic_output(),"%s%.6f",k?",":"",double(crops[index].xy[k]));
            if(!same)std::fprintf(diagnostic_output(),"],\"batch_one_text\":%s,\"batched_text\":%s}\n",quoted(one).c_str(),quoted(words).c_str());
            else std::fprintf(diagnostic_output(),"]}\n");
        }
    };
    // Use the same preprocessing, token decoding and verified row cache on
    // both passes. All indices map back to the original source crop. Retry
    // calls always use Medium, regardless of how Small classified the crop.
    const auto dispatch=[&](std::span<const RecognizerCall> jobs,std::span<const size_t> indices,
                            std::span<const gpu::Quad> input,bool retry_pass) {
    verified::PackedRows packed_rows;
    for(size_t call_index=0;call_index<jobs.size();++call_index) {
        const auto& call=jobs[call_index];
        if(cancelled())return false;
        const size_t first=call.first;const int samples=static_cast<int>(call.count),width=call.width,rows=call.rows();
        const bool small=!retry_pass && routed && small_for(indices[first]);
        if(!retry_pass && share_medium && !retry_order.empty() && !small) {
            direct_tail=medium_tail(call,indices);
            if(!direct_tail.empty())break;
        }
        progress(std::format("Recognizing text: group {}",result.recognizer_calls+1));
        auto& recognizer=small?*p.small_recognizer:p.recognizer;
        const bool pad_batch=fixed_batch && rows<=gpu::recognition_batch;
        const int bind_rows=pad_batch?gpu::recognition_batch:rows;
        const std::array<std::int64_t,4> shape{bind_rows,3,48,width};const auto binding=recognizer.bind(shape);
        bool recognizer_prepared=false;
        const auto prepare_recognizer=[&](const gpu::PackLayout& layout){
            const int used=call.packed?layout.rows:rows;
            if(call.packed)gpu::RectifyPacked(image,p.crops.get(),layout,binding.input,p.stream.get(),pack_labels);
            else gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(first),samples,binding.input,width,p.stream.get(),pack_labels);
            if(bind_rows>used)check(cudaMemsetAsync(binding.input+static_cast<size_t>(used)*3*48*width,0,static_cast<size_t>(bind_rows-used)*3*48*width*sizeof(float),p.stream.get()),"recognizer_pad_rows");
            check(cudaGetLastError(),"recognizer_preprocess");recognizer_prepared=true;};
        const int steps=static_cast<int>(binding.output_shape[1]),classes=static_cast<int>(binding.output_shape[2]);
        if(call.packed && steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
        const auto token_slots=static_cast<size_t>(rows)*steps;
        // Packed counts carry each slot's token count, then its gap-token count.
        const size_t count_ints=call.packed?2*static_cast<size_t>(call.layout.slots):static_cast<size_t>(samples);
        verified::Digest recognizer_key{};verified::Bytes recognizer_payload,recognizer_proof;bool recognizer_hit=false,profiled_call=false;
        bool cache_tokens=p.cache.enabled;
        // Small and Medium row proofs have separate cache identities.
        const bool reuse_rows=reuse_regions && call.packed && !pack_policy.medium && retry_batched;
        if(!reuse_rows && (p.cache.enabled || reuse_regions)){
            auto descriptor=authority;
            descriptor.reserve(authority.size()+256+size_t(samples)*224);
            verified::string(descriptor,recognizer.plan_digest());
            verified::string(descriptor,call.packed?"recognizer-packed-CTC-v1":"recognizer-whole-batch-CTC-v1");
            for(auto d:shape)verified::u64(descriptor,d);verified::u64(descriptor,rows);verified::u64(descriptor,steps);verified::u64(descriptor,classes);
            if(call.packed){
                // The layout binds which columns and timesteps each crop owns.
                verified::u64(descriptor,static_cast<std::uint64_t>(call.gap));verified::u64(descriptor,call.layout.slots);
                for(int k=0;k<call.layout.slots;++k){const auto& s=call.layout.slot[k];verified::u64(descriptor,s.crop-first);verified::u64(descriptor,s.row);verified::u64(descriptor,s.offset);verified::u64(descriptor,s.width);}
            }
            // Input identity preserves N and slot order. Width and window descriptors
            // bind the decoder; geometry is still rebuilt from current crops below.
            // Bind each slot's own crop: uploaded geometry is in routed order.
            for(int i=0;i<samples;++i)describe_crop(descriptor,input[first+i]);
            // The cascade has already checked for a complete frame match.
            // Its regional shortcut requires proof for every crop, including
            // every packed neighbour. Otherwise run that whole batch fresh.
            if(reuse_regions || !p.cache.key(descriptor,recognizer_key,recognizer_proof)){
                std::vector<gpu::Region> source_regions(static_cast<size_t>(samples));bool bounded=true;
                for(int i=0;i<samples && bounded;++i)bounded=regionalproof::recognizer(input[first+i],image.width,image.height,source_regions[i]);
                const bool regional=bounded && p.cache.regional(descriptor,std::span(source_regions.data(),source_regions.size()),recognizer_key);
                if(reuse_regions)cache_tokens=regional;
                else if(!regional){
                    prepare_recognizer(call.layout);recognizer_key=p.cache.fingerprint(binding.input,static_cast<size_t>(rows)*3*48*width*sizeof(float),descriptor,p.stream);
                }
            }
            if(cancelled())return false;
            recognizer_hit=cache_tokens && p.cache.recognizer.get(recognizer_key,recognizer_payload);
        }
        if(ahead) {
            auto found=std::find_if(rec_slots.begin(),rec_slots.end(),[&](const RecSlot& slot){return slot.ready && slot.first==first;});
            if(found==rec_slots.end()) {
                unsigned submitted{};
                for(size_t next=first;next<input.size() && submitted<rec_slots.size();next+=gpu::recognition_batch) {
                    if(cancel())break;
                    const int n=static_cast<int>(std::min<size_t>(gpu::recognition_batch,input.size()-next));if(n!=samples)break;
                    auto& slot=rec_slots[submitted];slot.first=next;auto* output=p.ahead_recognition.get()+submitted;
                    gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(next),samples,binding.input,width,p.stream.get(),pack_labels);check(cudaGetLastError(),"ahead_rectify");
                    recognizer.enqueue(p.stream.get(),2);
                    check(cudaMemsetAsync(output->tokens,0,token_slots*sizeof(gpu::Token),p.stream.get()),"ahead_initialize_tokens");
                    // Pass the tensor width actually bound (always 1024 here:
                    // buckets refuse this path), as the primary decode does.
                    gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(next),width,p.ids.get(),p.scores.get(),output->tokens,output->counts,p.stream.get());check(cudaGetLastError(),"ahead_decode");
                    check(cudaMemcpyAsync(slot.packet,output,offsetof(Impl::RecognizerPacket,tokens)+token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"ahead_recognition_packet");
                    slot.ready=true;++submitted;++result.recognizer_calls;
        if(routed)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
                }
                p.stream.wait();if(cancelled())return false;found=rec_slots.begin();
            }
            verified::append(recognizer_payload,found->packet->counts,size_t(samples)*sizeof(int));
            verified::append(recognizer_payload,found->packet->tokens,token_slots*sizeof(gpu::Token));
            found->ready=false;recognizer_hit=true;
        }
        const auto finish=[&](size_t queued){
            p.stream.wait();
            if(timing)for(size_t slot=0;slot<queued;++slot)
                measure_inference(retry_pass?timing->medium_retry:small?timing->small_recognition:timing->medium_recognition,slot);
        };
        const auto submit=[&](const gpu::PackLayout& layout,size_t slot=0,size_t count_offset=0){
            if(reuse_rows || !recognizer_prepared)prepare_recognizer(layout);
            const size_t physical_slots=call.packed?size_t(layout.rows)*steps:token_slots;
            const size_t physical_counts=call.packed?2ULL*layout.slots:count_ints;
            // Verified rows consume only the slot counts. Gap counts remain
            // available in the serial diagnostic path.
            constexpr size_t batch_tokens=gpu::recognition_batch*(gpu::pack_width/8);
            static_assert(batch_tokens*verified::PackedRows::group_calls<=8*1024);
            const size_t transfer_counts=reuse_rows?size_t(layout.slots):physical_counts;
            const size_t token_offset=slot*batch_tokens;
            if(reuse_rows && (slot>=verified::PackedRows::group_calls || physical_slots>batch_tokens ||
                              count_offset+transfer_counts>verified::PackedRows::count_capacity))
                throw std::logic_error("Packed recognition batch exceeds the reserved host buffers.");
            const TokenPacket fresh{{p.host_counts.reserve(count_offset+transfer_counts)+count_offset,transfer_counts},
                                    {p.host_tokens.reserve(token_offset+physical_slots)+token_offset,physical_slots}};
            const auto replay_before=recognizer.replay_stats();
            const auto enqueue_begin=timing?std::chrono::steady_clock::now():started;
            size_t upcoming=samples==gpu::recognition_batch?(input.size()-first-gpu::recognition_batch)/gpu::recognition_batch:0;
            if(buckets) {
                upcoming=0;
                for(size_t next=first+samples;next+samples<=input.size() && upcoming<2;next+=samples) {
                    if(width_for(indices[next])!=width || width_for(indices[next+samples-1])!=width)break;
                    ++upcoming;
                }
            }
            if(call.packed) {
                // Graph capture pays off only for repeated identical shapes on this engine.
                upcoming=0;
                for(size_t next=call_index+1;next<jobs.size() && upcoming<2 && (pad_batch || jobs[next].rows()==rows) && (retry_pass || !routed || small_for(indices[jobs[next].first])==small);++next)++upcoming;
            }
            if(pad_batch)upcoming=2;
            if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[3],p.stream.get()),"profile_recognizer_begin");
            enqueue_recognition(recognizer,static_cast<unsigned>(std::min<size_t>(upcoming,2)),slot);
            if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[4],p.stream.get()),"profile_recognizer_inference");
            if(timing)timing->recognizer_enqueue_ms+=elapsed_ms(enqueue_begin);
            if(buckets && verified::flag(L"OKUREAD_TEST_BUCKET_TRACE")){const auto replay_after=recognizer.replay_stats();std::printf("{\"event\":\"bucket_replay\",\"width\":%d,\"batch\":%d,\"hits\":%llu,\"captures\":%llu,\"memory_bytes\":%zu}\n",width,samples,static_cast<unsigned long long>(replay_after.replays-replay_before.replays),static_cast<unsigned long long>(replay_after.captures-replay_before.captures),recognizer.memory_bytes());}
            if(cache_tokens || reuse_rows || !fast_detector_post)check(cudaMemsetAsync(p.tokens.reserve(physical_slots),0,physical_slots*sizeof(gpu::Token),p.stream.get()),"initialize_bounded_token_output");
            else (void)p.tokens.reserve(physical_slots);
            if(call.packed)gpu::DecodePacked(binding.output,steps,classes,layout,p.ids.reserve(physical_slots),p.scores.reserve(physical_slots),
                p.tokens.reserve(physical_slots),p.counts.reserve(physical_counts),p.stream.get(),pack_labels);
            else gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(first),width,p.ids.reserve(physical_slots),p.scores.reserve(physical_slots),
                p.tokens.reserve(physical_slots),p.counts.reserve(samples),p.stream.get(),pack_labels);
            check(cudaGetLastError(),"recognizer_decode");
            if(diagnostic_trace){check(cudaEventRecord(gpu_timing.events[5],p.stream.get()),"profile_recognizer_decode");profiled_call=true;}
            check(cudaMemcpyAsync(fresh.counts.data(),p.counts.get(),fresh.counts.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"token_counts_metadata");
            check(cudaMemcpyAsync(fresh.tokens.data(),p.tokens.get(),fresh.tokens.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_token_metadata");
            if(!reuse_rows)finish(1);
            ++result.recognizer_calls;
            if(!retry_pass && routed && diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
            ++p.cache.rec_new;
            return fresh;
        };
        TokenPacket packet;
        if(reuse_rows){
            const auto prove=[&](std::span<const gpu::PackSlot> slots,verified::Digest& key) {
                return verified::packed_row_key(p.cache,image,input,slots,steps,classes,retry_pass,key);
            };
            const auto prior=packed_rows.hits;
            if(!packed_rows.gather(p.cache.recognizer,jobs,call_index,steps,prove,submit,finish,cancelled))return false;
            p.cache.rec_hits+=packed_rows.hits-prior;
            p.cache.rec_preprocess_skipped+=packed_rows.hits-prior;
            packet=packed_rows.packet(call_index);
        }else if(recognizer_hit){
            packet={{p.host_counts.reserve(count_ints),count_ints},{p.host_tokens.reserve(token_slots),token_slots}};
            packet.restore(recognizer_payload);
            if(!ahead){++p.cache.rec_hits;if(!recognizer_prepared)++p.cache.rec_preprocess_skipped;}
        }else packet=submit(call.layout);
        if((recognizer_hit || (reuse_rows && packed_rows.hits)) && verified::flag(L"OKUREAD_TEST_CACHE_BAD_COUNT"))
            packet.counts[0]=-1;
        if(diagnostic_trace && profiled_call){
            float inference{},decode{};check(cudaEventElapsedTime(&inference,gpu_timing.events[3],gpu_timing.events[4]),"profile_recognizer_inference_elapsed");
            check(cudaEventElapsedTime(&decode,gpu_timing.events[4],gpu_timing.events[5]),"profile_recognizer_decode_elapsed");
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
            const auto* tokens=call_tokens(call,sample,packet.tokens.data(),steps);
            // CTC indices cover the valid crop prefix, not the padded bucket
            // canvas. Match the pinned caller's denominator before projection.
            const auto valid_steps=std::min(steps,static_cast<int>(std::ceil(steps*std::min(width,model_crops[index].validWidth)/double(width))));
            const bool speculative=index>=crops.size();
            const auto& window=speculative?early[index-crops.size()].source:crops[index];
            auto* cut=cut_for(index);
            auto words=decode_recognition_words(window,std::span(tokens,static_cast<size_t>(n)),valid_steps,p.dictionary,
                                                speculative?0:parent[index],cut);
            if(retry_pass && retry_parity)compare_parity(index,words,std::span(tokens,static_cast<size_t>(n)));
            if(small){
                float minimum=1,mean=0;for(int j=0;j<n;++j){minimum=std::min(minimum,tokens[j].confidence);mean+=tokens[j].confidence;}if(n)mean/=n;
                const bool low_word=(cut && cut->weak) ||
                    std::any_of(words.begin(),words.end(),[](const Word& w){return w.confidence<.8F;});
                // Numeric signals from fresh Small output, without truth or page identity.
                const bool confidently_blank=n==0 && valid_steps>0 &&
                    model_crops[index].validWidth>=blank_veto_min_width && tokens[0].confidence>=blank_veto_threshold;
                if(audit_blanks && n==0)audited_blanks.emplace_back(index,tokens[0].confidence);
                const bool doubt=n==0 ? !(blank_veto && confidently_blank) :
                    low_word || minimum<.5F || mean<.95F || n*48.F/std::max(1,model_crops[index].validWidth)<.12F;
                if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_doubt\",\"rerun\":%s,\"minimum\":%.6f,\"mean\":%.6f,\"tokens\":%d,\"valid_width\":%d,\"height\":%.4f}\n",doubt?"true":"false",minimum,mean,n,model_crops[index].validWidth,double(height(crops[index])));
                if(doubt){
                    if(speculative)continue;
                    if(focus_squares && square_label(crops[index]) && words.size()==1 &&
                       words[0].text.size()==1 && words[0].confidence<.8F)
                        weak_glyph[index]=words[0].text[0];
                    if(retry_batched || retry_parity)retry_order.push_back(index);
                    if(!retry_batched || retry_parity){
                    if(cancelled())return false;
                    const auto retry_started=std::chrono::steady_clock::now();
                    const std::array<std::int64_t,4> retry_shape{1,3,48,1024};const auto retry=p.recognizer.bind(retry_shape);
                    gpu::RectifyBatch(image,p.crops.get(),int(first+sample),1,retry.input,1024,p.stream.get(),pack_labels);
                    enqueue_recognition(p.recognizer,2);++result.recognizer_calls;
                    const int rs=int(retry.output_shape[1]),rc=int(retry.output_shape[2]);
                    // Separate host packet: preserve the remaining Small samples and audit identity.
                    std::vector<gpu::Token> retry_tokens(rs);int retry_count{};
                    gpu::DecodeBatch(retry.output,1,rs,rc,p.crops.get(),int(first+sample),1024,p.ids.reserve(rs),p.scores.reserve(rs),p.tokens.reserve(rs),p.counts.reserve(1),p.stream.get());
                    check(cudaMemcpyAsync(&retry_count,p.counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_count");
                    check(cudaMemcpyAsync(retry_tokens.data(),p.tokens.get(),rs*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_tokens");p.stream.wait();
                    if(timing)measure_inference(timing->medium_retry);
                    if(retry_count<0 || retry_count>rs)throw std::runtime_error("Invalid doubt retry tensor.");
                    words=decode_recognition_words(crops[index],std::span(retry_tokens.data(),size_t(retry_count)),std::min(rs,int(std::ceil(rs*std::min(1024,model_crops[index].validWidth)/1024.))),p.dictionary,parent[index],cut_for(index));
                    if(retry_parity)retry_reference[index]=std::vector<gpu::Token>(retry_tokens.begin(),retry_tokens.begin()+retry_count);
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
            if(cancelled())return false;
            packet.save(p.cache.recognizer,recognizer_key);
        }
        if(p.cache.enabled && !reuse_rows)p.cache.remember(recognizer_proof,recognizer_key);
    }
    return true;
    };
    if(!dispatch(calls,order,geometry,false))return;
    if(!retry_order.empty()) {
        if(focus_squares)for(const auto i:retry_order)
            if(square_label(crops[i]))sampled[i]=sample_square_label(crops[i],true);
        const auto original_retries=retry_order.size();
        const bool packed_retries=packed && pack_policy.medium && retry_batched && !retry_diagnose;
        RetryPlan plan;
        if(packed_retries) {
            // Preserve the diagnostic that packs *all* Medium retries.
            plan.order=retry_order;
            std::vector<int> widths;
            for(const auto i:plan.order)widths.push_back(crops[i].validWidth);
            const bool dense=pack_policy.dense_crops && widths.size()>=size_t(pack_policy.dense_crops);
            plan.calls=plan_recognizer_calls(widths,0,widths.size(),true,pack_gap,retry_batch_limit,
                gpu::pack_width,pack_policy.row_crops,dense?gpu::pack_width:pack_policy.row_columns);
        }else if(pack_labels){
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
            if(cancelled())return;
            check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),retry_quads.size()*sizeof(gpu::Quad),
                cudaMemcpyHostToDevice,p.stream.get()),"retry_packed_geometry");
            if(!dispatch(plan.calls,plan.order,retry_quads,true))return;
            retry_order.clear();
            direct_tail={};
        }
        const bool pad_retry=fixed_batch && !retry_diagnose && retry_batch_limit==gpu::recognition_batch;
        std::vector<size_t> short_order;
        if(!retry_order.empty() && !retry_parity && p.compact_medium && pad_retry && retry_batched)
            short_order=compact_retries::take_short(retry_order,[&](size_t i){return crops[i].validWidth;});
        // Score short crops first. Blank and borderline results join the ordinary
        // Medium pass, whether the first pass used cached or fresh tokens.
        for(const bool compact:{true,false}) {
            // Direct rows always use W1024, even if a tall crop is narrow.
            // Add them after compact rechecks, before the full-width cache lookup.
            if(!compact && !direct_tail.empty())
                retry_order.insert(retry_order.end(),direct_tail.begin(),direct_tail.end());
            auto& pending=compact?short_order:retry_order;
            if(pending.empty())continue;
            if(cancelled())return;
            if(compact)p.compact_stats.rows+=pending.size();
            auto& model=compact?*p.compact_medium:p.recognizer;
            const int row_limit=compact?compact_retries::batch:retry_batch_limit;
            const int columns=compact?compact_retries::input_width:gpu::pack_width;
            const int readout=compact?compact_retries::readout_width:gpu::pack_width;
            const bool cache_retries=reuse_regions && pad_retry;
            std::vector<RetryProof> retry_proofs;
            const auto decode_retry=[&](size_t index,std::span<const gpu::Token> span,int steps){
                const int valid=std::min(steps,int(std::ceil(steps*std::min(readout,model_crops[index].validWidth)/double(readout))));
                // A parity-only batch must not replace the serial reading.
                return decode_recognition_words(crops[index],span,valid,p.dictionary,parent[index],
                                                retry_batched?cut_for(index):nullptr);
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
                const std::array<std::int64_t,4> shape{row_limit,3,48,columns};
                const auto binding=model.bind(shape);
                const int steps=int(binding.output_shape[1]);
                auto descriptor=authority;
                verified::string(descriptor,compact?"medium-retry-compact-row-v1":"medium-retry-row-N8-W1024-v1");
                for(auto d:shape)verified::u64(descriptor,d);
                verified::u64(descriptor,steps);
                verified::u64(descriptor,binding.output_shape[2]);
                const auto prefix=descriptor.size();
                verified::Bytes payload;
                int n{};
                const TokenPacket row{{&n,1},{p.host_tokens.reserve(steps),size_t(steps)}};
                retry_proofs.reserve(pending.size());
                // Write only to the consumed prefix and resize after iteration.
                for(const auto index:pending){
                    if(cancelled())return;
                    const auto& q=model_crops[index];
                    RetryProof proof;
                    gpu::Region region{};
                    if(regionalproof::recognizer(q,image.width,image.height,region)){
                        descriptor.resize(prefix);
                        describe_crop(descriptor,q);
                        proof.valid=p.cache.regional(descriptor,std::span(&region,1),proof.key);
                    }
                    if(proof.valid && p.cache.recognizer.get(proof.key,payload)){
                        row.restore(payload);
                        if(n<0 || n>steps)throw std::runtime_error("Invalid cached retry tensor.");
                        accept_retry(index,decode_retry(index,row.tokens.first(size_t(n)),steps));
                        if(compact)++p.compact_stats.cache_hits;
                        ++p.cache.rec_hits;++p.cache.rec_preprocess_skipped;
                        continue;
                    }
                    pending[retry_proofs.size()]=index;
                    retry_proofs.push_back(proof);
                }
                pending.resize(retry_proofs.size());
            }
            for(size_t first=0;first<pending.size();) {
                if(cancelled())return;
                const int batch=static_cast<int>(std::min<size_t>(row_limit,pending.size()-first));
                const int bind_rows=pad_retry?row_limit:batch;
                const std::array<std::int64_t,4> retry_shape{bind_rows,3,48,columns};const auto binding=model.bind(retry_shape);
                const int steps=int(binding.output_shape[1]),classes=int(binding.output_shape[2]);

                // Queue up to four fixed calls on the same stream. Each
                // decode owns a distinct slice of the existing token buffer. Only
                // the metadata transfer and wait span multiple calls.
                constexpr int group_calls=4, max_group=group_calls*gpu::recognition_batch;
                static_assert(max_group<=gpu::pack_capacity && max_group%compact_retries::batch==0);
                const bool combine=pad_retry && !retry_parity && size_t(steps)*max_group<=gpu::recognition_batch*gpu::pack_width;
                const int count=static_cast<int>(std::min<size_t>(combine?max_group:batch,pending.size()-first));
                std::array<gpu::Quad,max_group> retry_quads;
                for(int i=0;i<count;++i)retry_quads[i]=model_crops[pending[first+i]];
                const auto slots=size_t(count)*steps;
                const TokenPacket retry_packet{{p.host_counts.reserve(count),size_t(count)},{p.host_tokens.reserve(slots),slots}};
                DeviceBuffer<float> diagnostic_inputs;
                const size_t sample_elements=3ULL*48*columns;
                auto* tokens=p.tokens.reserve(slots);
                auto* counts=p.counts.reserve(count);
                if(cache_retries)check(cudaMemsetAsync(tokens,0,retry_packet.tokens.size_bytes(),p.stream.get()),"retry_clear_tokens");
                check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_batch_geometry");
                for(int offset=0;offset<count;offset+=row_limit) {
                    if(offset && cancelled()){p.stream.wait();return;}
                    const int rows=std::min(row_limit,count-offset);
                    gpu::RectifyBatch(image,p.crops.get(),offset,rows,binding.input,columns,p.stream.get(),pack_labels);
                    if(bind_rows>rows)check(cudaMemsetAsync(binding.input+rows*sample_elements,0,(bind_rows-rows)*sample_elements*sizeof(float),p.stream.get()),"retry_pad_rows");
                    check(cudaGetLastError(),"retry_batch_rectify");
                    if(retry_diagnose)check(cudaMemcpyAsync(diagnostic_inputs.reserve(rows*sample_elements),binding.input,rows*sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_save_crop_tensors");
                    enqueue_recognition(model,(pad_retry || first+row_limit<pending.size())?2:0,
                          static_cast<size_t>(offset/row_limit));
                    ++result.recognizer_calls;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_call\",\"samples\":%d,\"width\":%d}\n",rows,columns);
                    gpu::DecodeBatch(binding.output,rows,steps,classes,p.crops.get(),offset,readout,p.ids.reserve(slots),p.scores.reserve(slots),tokens+size_t(offset)*steps,counts+offset,p.stream.get(),pack_labels);
                    check(cudaGetLastError(),"retry_batch_decode");
                }
                check(cudaMemcpyAsync(retry_packet.counts.data(),counts,retry_packet.counts.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_counts");
                check(cudaMemcpyAsync(retry_packet.tokens.data(),tokens,retry_packet.tokens.size_bytes(),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_tokens");
                p.stream.wait();
                if(timing)for(int offset=0;offset<count;offset+=row_limit) {
                    // Retry rows precede direct rows even after cache hits.
                    // Attribute each shared call exactly once, to retries.
                    const bool retry=compact || small_for(pending[first+offset]);
                    measure_inference(retry?timing->medium_retry:timing->medium_recognition,
                                      static_cast<size_t>(offset/row_limit));
                }
                for(int i=0;i<count;++i){
                    const auto index=pending[first+i];const int n=retry_packet.counts[i];if(n<0 || n>steps)throw std::runtime_error("Invalid batched retry tensor.");
                    const auto span=std::span(retry_packet.tokens.data()+size_t(i)*steps,size_t(n));
                    if(cache_retries && retry_proofs[first+i].valid){
                        const TokenPacket row{retry_packet.counts.subspan(i,1),retry_packet.tokens.subspan(size_t(i)*steps,steps)};
                        row.save(p.cache.recognizer,retry_proofs[first+i].key);
                        ++p.cache.rec_new;
                    }
                    auto words=decode_retry(index,span,steps);
                    if(retry_parity)compare_parity(index,words,span);
                    if(retry_diagnose && crops.size()>=8) {
                        const auto& one=decoded[index];bool differs=one.size()!=words.size();
                        for(size_t j=0;j<std::min(one.size(),words.size());++j)differs=differs || one[j].text!=words[j].text || std::abs(one[j].confidence-words[j].confidence)>1e-3F;
                        static unsigned diagnosed{};
                        if(differs && diagnosed<diagnosis_limit){
                            ++diagnosed;
                            DeviceBuffer<gpu::Quad> diagnostic_quads;DeviceBuffer<float> real_tensors;
                            std::array<gpu::Quad,8> q{};for(size_t j=0;j<8;++j)q[j]=crops[(index+j)%crops.size()];
                            check(cudaMemcpyAsync(diagnostic_quads.reserve(8),q.data(),sizeof(q),cudaMemcpyHostToDevice,p.stream.get()),"diagnostic_real_geometry");
                            gpu::RectifyBatch(image,diagnostic_quads.get(),0,8,real_tensors.reserve(8*sample_elements),1024,p.stream.get());
                            // Preserve the exact original crop tensor; never read image tensors to CPU.
                            check(cudaMemcpyAsync(real_tensors.get(),diagnostic_inputs.get()+size_t(i)*sample_elements,sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_identical_sample");
                            const auto infer=[&](int samples,bool duplicate){
                                const std::array<std::int64_t,4> shape{samples,3,48,1024};const auto b=p.recognizer.bind(shape);
                                for(int j=0;j<samples;++j)check(cudaMemcpyAsync(b.input+size_t(j)*sample_elements,real_tensors.get()+(duplicate?0:size_t(j)*sample_elements),sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_tensor_copy");
                                p.recognizer.enqueue(p.stream.get());std::vector<float> probabilities(size_t(b.output_shape[1])*size_t(b.output_shape[2]));
                                check(cudaMemcpyAsync(probabilities.data(),b.output,probabilities.size()*sizeof(float),cudaMemcpyDeviceToHost,p.stream.get()),"diagnostic_output_probabilities");p.stream.wait();return probabilities;
                            };
                            const auto alone=infer(1,false),copies=infer(8,true),mixed=infer(8,false);
                            if(alone.size()!=copies.size() || alone.size()!=mixed.size())throw std::runtime_error("Diagnostic output shapes differ.");
                            double duplicate_delta{},mixed_delta{};
                            for(size_t j=0;j<alone.size();++j){if(!std::isfinite(alone[j]) || !std::isfinite(copies[j]) || !std::isfinite(mixed[j]))throw std::runtime_error("Nonfinite diagnostic output.");duplicate_delta=std::max(duplicate_delta,std::abs(double(alone[j])-copies[j]));mixed_delta=std::max(mixed_delta,std::abs(double(alone[j])-mixed[j]));}
                            std::fprintf(diagnostic_output(),"{\"event\":\"retry_tensor_diagnosis\",\"crop\":%zu,\"fallback\":%s,\"duplicate_max_abs\":%.9g,\"mixed_max_abs\":%.9g,\"identical_tensor\":true,\"other_real_crops\":7,\"output_kind\":\"post_softmax_probability\"}\n",index,fallback?"true":"false",duplicate_delta,mixed_delta);
                            if(diagnosed==1)std::fprintf(diagnostic_output(),"{\"event\":\"retry_engine_inspector\",\"medium_plan_sha256\":\"%s\",\"bf16_recipe\":%s,\"inspector\":%s}\n",p.recognizer.plan_digest().c_str(),p.recognizer.bf16()?"true":"false",p.recognizer.test_layer_information().c_str());
                        }
                    }
                    if(retry_batched)accept_retry(index,std::move(words));
                }
                first+=count;
            }
        }
        if(retry_parity)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":%zu,\"text_differences\":%zu,\"confidence_failures\":%zu,\"maximum_confidence_delta\":%.9f,\"maximum_word_delta\":%.9f,\"maximum_token_delta\":%.9f,\"batch\":%d,\"width\":1024}\n",crops.size()-begin,original_retries,text_differences,confidence_failures,maximum_confidence_delta,maximum_word_delta,maximum_token_delta,retry_batch_limit);
    }
    else if(retry_parity)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":0,\"text_differences\":0,\"confidence_failures\":0,\"maximum_confidence_delta\":0,\"maximum_word_delta\":0,\"maximum_token_delta\":0,\"batch\":%d,\"width\":1024}\n",crops.size()-begin,retry_batch_limit);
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
    };
    mark(&PipelineTiming::detection_ms);
    recognize(0,false);
    if(cancelled())return;
    std::vector<gpu::Quad> tracked;
    size_t upright{};
    for(size_t i=0;i<primary_count;++i) {
        const auto& q=crops[i];
        const auto& words=staged_words[i];
        if(tracked.size()<32 && tracking_evidence(q,words)>=3)tracked.push_back(q);
        if(std::abs(q.xy[3]-q.xy[1])<=.15F*(q.xy[2]-q.xy[0]) && !words.empty() &&
           std::all_of(words.begin(),words.end(),[](const auto& w){return w.confidence>=.95F;}))++upright;
    }
    const bool upright_page=upright>=24 && upright*4>=primary_count*3;
    const auto columns=fragmented_stacks(std::span(crops).first(primary_count),staged_words);
    for(size_t k=0;k<columns.size() && crops.size()<maximum_words;++k) {
        const auto& column=columns[k];
        const auto i=column.parts.front();
        if(std::any_of(column.parts.begin(),column.parts.end(),[&](size_t j) {
            const auto& c=candidates[parent[j]];
            return c.seam_group || c.clipped;
        }))continue;
        alternatives.push_back({i,Trial::fragments,{},false,k});
        for(int width_px:{24,28,32}) {
            if(crops.size()>=maximum_words)break;
            trial.push_back(alternatives.size()-1);
            auto frame=column.frame;
            frame.validWidth=width_px*(frame.internalEdges/gpu::Quad::stack_cell_unit);
            crops.push_back(frame);
            parent.push_back(parent[i]);
        }
    }
    for(size_t i=0;i<primary_count && crops.size()+4<=maximum_words && alternatives.size()<32;++i) {
        auto& original=staged_words[i];
        const auto append=[&](const gpu::Quad& q) {
            trial.push_back(alternatives.size()-1);
            crops.push_back(q);parent.push_back(parent[i]);
        };
        if(auto frame=stack_frame(crops[i])) {
            if(std::any_of(original.begin(),original.end(),[](const Word& w) {
                return !w.needs_verification && w.confidence>=.94F && w.text.size()>=2;
            }))continue;
            const auto ratio=recognition_width(*frame)/recognition_height(*frame);
            const auto estimate=int(std::round(ratio*1.1F));
            alternatives.push_back({i,Trial::stack,{}});
            for(int n=std::max(3,estimate-1);n<=std::min(10,estimate+1);++n) {
                frame->validWidth=32*n;
                frame->internalEdges=n*gpu::Quad::stack_cell_unit;
                append(*frame);
            }
            const auto hint=column_hints.find(i);
            if(hint!=column_hints.end()) {
                const int n=static_cast<int>(hint->second.size());
                if(std::abs(n-estimate)<=2) {
                    frame->internalEdges=n*gpu::Quad::stack_cell_unit;
                    frame->validWidth=24*n;
                    append(*frame);
                }
            }
        } else if(tracked_style(crops[i],original,tracked)) {
            group_tracked_letters(crops[i],original);
            if(!tracking_evidence(crops[i],original))continue;
            auto narrower=crops[i];
            narrower.validWidth/=2;
            alternatives.push_back({i,Trial::tracking,{}});
            append(narrower);
        } else if(try_inverted(crops[i],original,upright_page)) {
            if(auto opposite=reversed_crop(crops[i])) {
                alternatives.push_back({i,Trial::inverted,{}});
                append(*opposite);
            }
        } else if(!upright_page && try_caption_spacing(crops[i],original)) {
            alternatives.push_back({i,Trial::spacing,{}});
            auto wider=crops[i];
            wider.validWidth=gpu::pack_width;
            append(wider);
        }
    }
    if(!trial.empty())recognize(extra_begin,false,true);
    for(auto& choice:alternatives) {
        auto& original=staged_words[choice.first];
        if(choice.ambiguous || !choice.reading)continue;
        if(choice.kind==Trial::fragments) {
            const auto& column=columns[choice.column];
            if(!column.confirms(choice.reading->text) || overlaps_privacy(*choice.reading,masks))continue;
            for(auto i:column.parts)staged_words[i].clear();
            original.push_back(std::move(*choice.reading));
            continue;
        }
        if(!prefer_opposite_vertical(original,std::span(&*choice.reading,1)))continue;
        original.clear();
        original.push_back(std::move(*choice.reading));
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
        for(size_t group=0;group<seam_choices.size();++group) {
            if(!use_window[group])continue;
            const auto& frames=seam_choices[group];
            std::erase_if(flat_fallbacks,[&](const Candidate& c) {
                return seam_window_replaced(c.quad,c.clipped?c.cut:0,frames);
            });
            // A curve refused on a cut piece does not veto a verified whole line.
            std::erase_if(unsupported,[&](Box block) {
                if(area(block)<=0 || std::none_of(cut_unsupported.begin(),cut_unsupported.end(),[&](Box cut){
                    return cut.left==block.left && cut.top==block.top && cut.right==block.right && cut.bottom==block.bottom;
                }))return false;
                return std::any_of(frames.begin(),frames.end(),[&](const gpu::Quad& frame){
                    return intersection(block,bounds(frame.xy))>=.8F*area(block);
                });
            });
        }
        fallback_index=Index{};
        for(size_t i=0;i<flat_fallbacks.size();++i)fallback_index.add(bounds(flat_fallbacks[i].quad.xy),i);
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
    for(auto& word:result.words)
        if(std::any_of(unsupported.begin(),unsupported.end(),[&](Box block) { return intersection(bounds(word.quad.data()),block)>0; }))
            word.geometry_valid=false;
    const auto primary_crops=crops.size();
    for(auto flat:flat_fallbacks) {
        if(!flat.recognition_retry)continue;
        const auto box=bounds(flat.quad.xy);double covered{};
        // A second observation of the same line must sample the chosen
        // direction too. Otherwise a flat retry can publish an upside-down
        // fragment next to a complete, correctly oriented curved word.
        for(const auto id:inverted) {
            const auto& other=candidates[id];
            if(!seam_candidate_active(other))continue;
            const auto original=bounds(other.quad.xy);
            if(intersection(original,box)<.85F*std::max(area(original),area(box)))continue;
            const auto& a=flat.quad.xy;
            const auto& b=other.quad.xy;
            const float dot=(a[2]-a[0])*(b[2]-b[0])+(a[3]-a[1])*(b[3]-b[1]);
            if(dot>-.98F*width(flat.quad)*width(other.quad))continue;
            if(auto reversed=reversed_crop(flat.quad))flat.quad=*reversed;
            break;
        }
        const auto band_height=height(flat.quad);
        for(const auto& word:result.words) {
            if(word.needs_verification || !(word.confidence>=.8F) || !word.geometry_valid)continue;
            const auto word_box=bounds(word.quad.data());
            // A large title extending into a small label's band does not
            // establish that the small label was read.
            if(band_height<=48.F && word_box.bottom-word_box.top>2*band_height)continue;
            covered+=intersection(box,word_box);
        }
        // A same-line fragment retry may already be mostly covered by partial
        // readings; its purpose is to recognize their missing whole-word span.
        // Tall curved crops can report mostly confident text while omitting a
        // whole word. Give their independently qualified flat crop more room
        // to retry. Measure the line quad so tilt does not inflate its height.
        const double coverage_needed=band_height>=64 ? .85 : .55;
        if(covered>=area(box)*coverage_needed && !flat.fragment_retry) {
            // A fallback line merges the flat copies of every tile's piece. Its
            // other pieces can be read while the one that asked for this retry
            // is not: a straight piece cut by a tile seam can have its curve fit
            // refused, which removes it from the primary candidates. Retry the
            // line when such a piece has almost no confident reading of its own.
            const bool unread=std::any_of(retry_sources.begin(),retry_sources.end(),[&](Box piece) {
                if(area(piece)<=0 || intersection(piece,box)<.8F*area(piece))return false;
                double read{};
                for(const auto& word:result.words)
                    if(!word.needs_verification && word.confidence>=.8F)
                        read+=intersection(piece,bounds(word.quad.data()));
                return read<area(piece)*.25;
            });
            if(!unread)continue;
        }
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
        if(found.size()!=crops.size()-primary_crops)recognize(primary_crops,true);
        else for(size_t i=0;i<found.size();++i) {
            auto words=early[found[i]].words;
            for(auto& word:words)word.line=parent[primary_crops+i];
            publish(primary_crops+i,words,true);
        }
    }
    if(cancelled())return;
    // Resolve clipped detector duplicates before source fitting/export can
    // let the fragment claim the complete word's screen position. Use fresh
    // metadata only; no retained text, image readback or confidence promotion.
    for(auto& fragment:result.words) {
        if(fragment.text.empty() || fragment.text.size()>2 || fragment.line>=candidates.size() || !candidates[fragment.line].clipped)continue;
        const auto& crop=candidates[fragment.line];
        for(const auto i:word_index.nearby(bounds(crop.quad.xy))) {
            const auto& whole=result.words[i];
            if(whole.line>=candidates.size() || candidates[whole.line].edge)continue;
            if(clipped_fragment_of_word(fragment,crop.quad,true,whole,candidates[whole.line].quad,false,crop.cut)) {
                fragment.text.clear();break;
            }
        }
    }
    // The selected tile arm may contain both a fused word from one half of
    // the line and the same text with its gap from the other half.
    constexpr unsigned horizontal_cuts=seam_cut_top | seam_cut_bottom;
    for(auto& joined:result.words) {
        if(joined.text.size()<4 || joined.line>=candidates.size())continue;
        const auto& crop=candidates[joined.line];
        const unsigned cut=crop.cut & horizontal_cuts;
        if(!crop.seam_group || crop.seam_window || !crop.clipped ||
           (cut!=seam_cut_top && cut!=seam_cut_bottom))continue;
        const auto nearby=word_index.nearby(bounds(joined.quad.data()));
        for(const auto first_index:nearby) {
            const auto& first=result.words[first_index];
            if(first.line==joined.line || first.line>=candidates.size() || first.text.size()<2 ||
               first.text.size()+2>joined.text.size() || !joined.text.starts_with(first.text))continue;
            const auto& split=candidates[first.line];
            if(split.seam_group!=crop.seam_group || !split.clipped ||
               (split.cut & horizontal_cuts)!=(cut ^ horizontal_cuts))continue;
            if(std::any_of(nearby.begin(),nearby.end(),[&](size_t second_index) {
                const auto& second=result.words[second_index];
                return second.line==first.line && joined_seam_duplicate(joined,first,second);
            })) {
                joined.text.clear();
                break;
            }
        }
    }
    result.words.erase(std::remove_if(result.words.begin(),result.words.end(),[](const Word& word){return word.text.empty();}),result.words.end());
    // Refused curves protect source ink, including overlapping observations.
    // Only an independently qualified flat retry can recover drawing below.
    for(auto& word:result.words)if(std::any_of(unsupported.begin(),unsupported.end(),[&](Box block) { return intersection(bounds(word.quad.data()),block)>0; })) {
        // The unsupported warp vetoes aligned painting, not independently
        // confident recognition from the original rectangular crop.
        word.geometry_valid=false;
    }
    mark(&PipelineTiming::fallback_ms);
}

} // namespace okuread::prototype
