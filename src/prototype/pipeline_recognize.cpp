// Recognition stage: primary & fallback word recognition, Small/Medium packed
// batching, doubt retries, seam-choice resolution, and duplicate suppression.
#include "pipeline_internal.hpp"

namespace okuread::prototype {

void Pipeline::Impl::run_recognition_stage(AnalyzeContext& ctx) {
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

    std::vector<gpu::Quad> crops;std::vector<unsigned> parent;
    for(size_t i=0;i<candidates.size();++i)for(const auto& part:windows(candidates[i].quad)) {
        if(crops.size()>=maximum_words)throw std::length_error("Recognition windows exceed the finite prototype bound.");
        crops.push_back(part);parent.push_back(static_cast<unsigned>(i));
    }
    if(!crops.empty())check(cudaMemcpyAsync(p.crops.reserve(crops.size()),crops.data(),crops.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_recognition_geometry");
    Index word_index;size_t text_bytes=0;
    std::vector<std::vector<Word>> staged_words(seam_choices.empty()?0:crops.size());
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
        if(fallback || staged_words.empty()){consume(index,words,fallback);return;}
        for(const auto& word:words) {
            staged_bytes+=word.text.size();
            if(staged_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
        }
        staged_words[index]=std::move(words);
    };
    const auto recognize=[&](size_t begin,bool fallback) {
    const bool routed=bool(p.small_recognizer);
    const bool buckets=p.cache.testing && verified::flag(L"OKUREAD_TEST_RECOGNIZER_BUCKETS");
    if(buckets && (p.cache.enabled || ahead))throw std::runtime_error("Bucket experiment requires fresh serial inference.");
    const bool ordered=buckets || routed;
    std::vector<size_t> order(ordered?crops.size():0);std::iota(order.begin(),order.end(),0);
    const auto small_for=[&](size_t i){return routed && height(crops[i])<=48;};
    if(routed)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return small_for(a)>small_for(b);});
    const auto width_for=[&](size_t i){return crops[i].validWidth<=256?256:crops[i].validWidth<=512?512:1024;};
    if(buckets)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return width_for(a)<width_for(b);});
    std::vector<gpu::Quad> sorted;if(ordered)sorted.reserve(crops.size());if(ordered)for(auto i:order)sorted.push_back(crops[i]);
    if(ordered && !sorted.empty())check(cudaMemcpyAsync(p.crops.reserve(sorted.size()),sorted.data(),sorted.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"bucket_geometry");
    std::vector<std::vector<Word>> decoded(ordered?crops.size():0);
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
    std::vector<std::pair<size_t,float>> audited_blanks;
    std::vector<size_t> retry_order;std::map<size_t,std::vector<gpu::Token>> retry_reference;
    struct RecSlot {size_t first{};bool ready{};Impl::RecognizerPacket* packet{};};
    std::array<RecSlot,4> rec_slots;
    if(ahead)for(size_t i=0;i<rec_slots.size();++i)rec_slots[i].packet=p.ahead_host_recognition[i].get();

    // Packing places several Small crops side by side in each W1024 row of
    // the unchanged N1..8 profile; Medium crops keep one crop per row unless a
    // private sweep knob packs them; the private switch restores one per row.
    const auto pack_policy=recognizer_pack_policy();const int pack_gap=pack_policy.gap;
    const bool packed=pack_gap>=0 && !buckets && !ahead;
    // Bind the canonical full recognition batch (N=8, W=1024) for partial
    // trailing groups so both recognizers keep one steady CUDA graph without
    // extra contexts or VRAM. Unused rows are zeroed on GPU before inference
    // and never decoded. Private switch OKUREAD_TEST_REC_UNPADDED=1 restores
    // exact-row binding for same-binary A/B comparison.
    const bool fixed_batch=!verified::flag(L"OKUREAD_TEST_REC_UNPADDED") && !buckets && !ahead;
    const auto position_index=[&](size_t position){return ordered?order[position]:position;};
    std::vector<int> valid_widths(crops.size());
    for(size_t position=begin;position<crops.size();++position)valid_widths[position]=crops[position_index(position)].validWidth;
    std::vector<RecognizerCall> calls;
    for(size_t run=begin;run<crops.size();) {
        size_t end=run+1;
        while(end<crops.size() && (!routed || small_for(order[end])==small_for(order[run])) && (!buckets || width_for(order[end])==width_for(order[run])))++end;
        const bool dense_run=pack_policy.dense_crops && end-run>=static_cast<size_t>(pack_policy.dense_crops);
        const bool pack_run=packed && (pack_policy.medium || (routed && small_for(order[run]) && (dense_run || pack_policy.small_runs)));
        const int row_columns=dense_run?gpu::pack_width:pack_policy.row_columns;
        auto part=plan_recognizer_calls(valid_widths,run,end,pack_run,std::max(0,pack_gap),buckets?32:gpu::recognition_batch,buckets?width_for(order[run]):gpu::pack_width,pack_policy.row_crops,row_columns);
        calls.insert(calls.end(),part.begin(),part.end());run=end;
    }
    if(diagnostic_trace)for(size_t position=begin;position<crops.size();++position)
        std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_crop\",\"small\":%s,\"fallback\":%s,\"valid_width\":%d}\n",routed && small_for(order[position])?"true":"false",fallback?"true":"false",valid_widths[position]);
    for(size_t call_index=0;call_index<calls.size();++call_index) {
        const auto& call=calls[call_index];
        if(cancelled())return;
        const size_t first=call.first;const int samples=static_cast<int>(call.count),width=call.width,rows=call.rows();
        progress(std::format("Recognizing text: group {}",result.recognizer_calls+1));
        auto& recognizer=routed && small_for(order[first])?*p.small_recognizer:p.recognizer;
        const bool pad_batch=fixed_batch && rows<=gpu::recognition_batch;
        const int bind_rows=pad_batch?gpu::recognition_batch:rows;
        const std::array<std::int64_t,4> shape{bind_rows,3,48,width};const auto binding=recognizer.bind(shape);
        bool recognizer_prepared=false;const auto prepare_recognizer=[&]{
            if(call.packed)gpu::RectifyPacked(image,p.crops.get(),call.layout,binding.input,p.stream.get());
            else gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(first),samples,binding.input,width,p.stream.get());
            if(bind_rows>rows)check(cudaMemsetAsync(binding.input+static_cast<size_t>(rows)*3*48*width,0,static_cast<size_t>(bind_rows-rows)*3*48*width*sizeof(float),p.stream.get()),"recognizer_pad_rows");
            check(cudaGetLastError(),"recognizer_preprocess");recognizer_prepared=true;};
        const int steps=static_cast<int>(binding.output_shape[1]),classes=static_cast<int>(binding.output_shape[2]);
        if(call.packed && steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
        const auto token_slots=static_cast<size_t>(rows)*steps;
        // Packed counts carry each slot's token count, then its gap-token count.
        const size_t count_ints=call.packed?2*static_cast<size_t>(call.layout.slots):static_cast<size_t>(samples);
        verified::Digest recognizer_key{};verified::Bytes recognizer_payload,recognizer_proof;bool recognizer_hit=false,profiled_call=false;
        if(p.cache.enabled){
            auto descriptor=authority;verified::string(descriptor,call.packed?"recognizer-packed-CTC-v1":"recognizer-whole-batch-CTC-v1");
            for(auto d:shape)verified::u64(descriptor,d);verified::u64(descriptor,rows);verified::u64(descriptor,steps);verified::u64(descriptor,classes);
            if(call.packed){
                // The layout binds which columns and timesteps each crop owns.
                verified::u64(descriptor,static_cast<std::uint64_t>(pack_gap));verified::u64(descriptor,call.layout.slots);
                for(int k=0;k<call.layout.slots;++k){const auto& s=call.layout.slot[k];verified::u64(descriptor,s.crop-first);verified::u64(descriptor,s.row);verified::u64(descriptor,s.offset);verified::u64(descriptor,s.width);}
            }
            // Input identity preserves N and slot order. Width and window descriptors
            // bind the decoder; geometry is still rebuilt from current crops below.
            // Bind each slot's own crop: uploaded geometry is in routed order.
            for(int i=0;i<samples;++i){const auto& q=crops[position_index(first+i)];verified::u64(descriptor,q.validWidth);verified::u64(descriptor,q.internalEdges);verified::append(descriptor,q.xy,sizeof(q.xy));const auto& r=q.ribbon;const double values[]{r.ox,r.oy,r.ux,r.uy,r.vx,r.vy,r.a,r.b,r.c,r.h0,r.h1,r.start,r.end,r.protectLeft,r.protectTop,r.protectRight,r.protectBottom};verified::append(descriptor,values,sizeof(values));verified::u64(descriptor,r.valid);verified::u64(descriptor,r.unsupported);}
            // Exact whole-source matches bypass regional-root construction.
            // On a changed frame, bind every possible source sampler address;
            // unproved geometry keeps the normalized-tensor proof fallback.
            if(!p.cache.key(descriptor,recognizer_key,recognizer_proof)){
                std::vector<gpu::Region> source_regions(static_cast<size_t>(samples));bool bounded=true;
                for(int i=0;i<samples && bounded;++i)bounded=regionalproof::recognizer(crops[position_index(first+i)],image.width,image.height,source_regions[i]);
                const bool regional=bounded && p.cache.regional(descriptor,std::span(source_regions.data(),source_regions.size()),recognizer_key);
                if(!regional){
                    prepare_recognizer();recognizer_key=p.cache.fingerprint(binding.input,static_cast<size_t>(rows)*3*48*width*sizeof(float),descriptor,p.stream);
                }
            }
            if(cancelled())return;
            recognizer_hit=p.cache.recognizer.get(recognizer_key,recognizer_payload);
        }
        if(ahead) {
            auto found=std::find_if(rec_slots.begin(),rec_slots.end(),[&](const RecSlot& slot){return slot.ready && slot.first==first;});
            if(found==rec_slots.end()) {
                unsigned submitted{};
                for(size_t next=first;next<crops.size() && submitted<rec_slots.size();next+=gpu::recognition_batch) {
                    if(cancel())break;
                    const int n=static_cast<int>(std::min<size_t>(gpu::recognition_batch,crops.size()-next));if(n!=samples)break;
                    auto& slot=rec_slots[submitted];slot.first=next;auto* output=p.ahead_recognition.get()+submitted;
                    gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(next),samples,binding.input,width,p.stream.get());check(cudaGetLastError(),"ahead_rectify");
                    recognizer.enqueue(p.stream.get(),2);
                    check(cudaMemsetAsync(output->tokens,0,token_slots*sizeof(gpu::Token),p.stream.get()),"ahead_initialize_tokens");
                    // Pass the tensor width actually bound (always 1024 here:
                    // buckets refuse this path), as the primary decode does.
                    gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(next),width,p.ids.get(),p.scores.get(),output->tokens,output->counts,p.stream.get());check(cudaGetLastError(),"ahead_decode");
                    check(cudaMemcpyAsync(slot.packet,output,offsetof(Impl::RecognizerPacket,tokens)+token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"ahead_recognition_packet");
                    slot.ready=true;++submitted;++result.recognizer_calls;
        if(routed)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small_for(order[first])?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
                }
                p.stream.wait();if(cancelled())return;found=rec_slots.begin();
            }
            verified::append(recognizer_payload,found->packet->counts,size_t(samples)*sizeof(int));
            verified::append(recognizer_payload,found->packet->tokens,token_slots*sizeof(gpu::Token));
            found->ready=false;recognizer_hit=true;
        }
        if(!recognizer_hit && !recognizer_prepared)prepare_recognizer();
        if(recognizer_hit && !recognizer_prepared && !ahead)++p.cache.rec_preprocess_skipped;
        if(recognizer_hit && verified::flag(L"OKUREAD_TEST_CACHE_BAD_COUNT")){int bad=-1;std::memcpy(recognizer_payload.data(),&bad,sizeof(bad));}
        if(recognizer_hit){
            const size_t count_bytes=count_ints*sizeof(int),token_bytes=token_slots*sizeof(gpu::Token);
            if(recognizer_payload.size()!=count_bytes+token_bytes)throw std::runtime_error("Truncated cached token batch.");
            std::memcpy(p.host_counts.reserve(count_ints),recognizer_payload.data(),count_bytes);std::memcpy(p.host_tokens.reserve(token_slots),recognizer_payload.data()+count_bytes,token_bytes);if(!ahead)++p.cache.rec_hits;
        }else{
        const auto replay_before=recognizer.replay_stats();
        const auto enqueue_begin=timing?std::chrono::steady_clock::now():started;
        size_t upcoming=samples==gpu::recognition_batch?(crops.size()-first-gpu::recognition_batch)/gpu::recognition_batch:0;
        if(buckets) {
            upcoming=0;
            for(size_t next=first+samples;next+samples<=crops.size() && upcoming<2;next+=samples) {
                if(width_for(order[next])!=width || width_for(order[next+samples-1])!=width)break;
                ++upcoming;
            }
        }
        if(call.packed) {
            // Graph capture pays off only for repeated identical shapes on this engine.
            upcoming=0;
            for(size_t next=call_index+1;next<calls.size() && upcoming<2 && (pad_batch || calls[next].rows()==rows) && (!routed || small_for(order[calls[next].first])==small_for(order[first]));++next)++upcoming;
        }
        if(pad_batch)upcoming=2;
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[3],p.stream.get()),"profile_recognizer_begin");
        recognizer.enqueue(p.stream.get(),static_cast<unsigned>(std::min<size_t>(upcoming,2)));
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[4],p.stream.get()),"profile_recognizer_inference");
        if(timing)timing->recognizer_enqueue_ms+=elapsed_ms(enqueue_begin);
        if(buckets && verified::flag(L"OKUREAD_TEST_BUCKET_TRACE")){const auto replay_after=recognizer.replay_stats();std::printf("{\"event\":\"bucket_replay\",\"width\":%d,\"batch\":%d,\"hits\":%llu,\"captures\":%llu,\"memory_bytes\":%zu}\n",width,samples,static_cast<unsigned long long>(replay_after.replays-replay_before.replays),static_cast<unsigned long long>(replay_after.captures-replay_before.captures),recognizer.memory_bytes());}
        if(p.cache.enabled || !fast_detector_post)check(cudaMemsetAsync(p.tokens.reserve(token_slots),0,token_slots*sizeof(gpu::Token),p.stream.get()),"initialize_bounded_token_output");
        else (void)p.tokens.reserve(token_slots);
        if(call.packed)gpu::DecodePacked(binding.output,steps,classes,call.layout,p.ids.reserve(token_slots),p.scores.reserve(token_slots),
            p.tokens.reserve(token_slots),p.counts.reserve(count_ints),p.stream.get());
        else gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(first),width,p.ids.reserve(token_slots),p.scores.reserve(token_slots),
            p.tokens.reserve(token_slots),p.counts.reserve(samples),p.stream.get());
        check(cudaGetLastError(),"recognizer_decode");
        if(diagnostic_trace){check(cudaEventRecord(gpu_timing.events[5],p.stream.get()),"profile_recognizer_decode");profiled_call=true;}
        check(cudaMemcpyAsync(p.host_counts.reserve(count_ints),p.counts.get(),count_ints*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"token_counts_metadata");
        check(cudaMemcpyAsync(p.host_tokens.reserve(token_slots),p.tokens.get(),token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_token_metadata");p.stream.wait();++result.recognizer_calls;
        if(routed)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small_for(order[first])?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
        ++p.cache.rec_new;
        }
        if(diagnostic_trace && profiled_call){
            float inference{},decode{};check(cudaEventElapsedTime(&inference,gpu_timing.events[3],gpu_timing.events[4]),"profile_recognizer_inference_elapsed");
            check(cudaEventElapsedTime(&decode,gpu_timing.events[4],gpu_timing.events[5]),"profile_recognizer_decode_elapsed");
            std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_call_profile\",\"packed\":%s,\"small\":%s,\"rows\":%d,\"inference_ms\":%.6f,\"decode_ms\":%.6f}\n",call.packed?"true":"false",routed && small_for(order[first])?"true":"false",rows,inference,decode);
        }
        if(call.packed && diagnostic_trace){
            int gap_tokens{},columns{};for(int k=0;k<call.layout.slots;++k){gap_tokens+=std::max(0,p.host_counts.get()[call.layout.slots+k]);columns+=call.layout.slot[k].width;}
            std::fprintf(diagnostic_output(),"{\"event\":\"packed_call\",\"small\":%s,\"retry\":false,\"fallback\":%s,\"rows\":%d,\"crops\":%d,\"crop_columns\":%d,\"gap\":%d,\"gap_tokens\":%d}\n",routed && small_for(order[first])?"true":"false",fallback?"true":"false",rows,samples,columns,pack_gap,gap_tokens);
        }
        for(int sample=0;sample<samples;++sample) {
            const int slot=call.packed?call.slot_of[static_cast<size_t>(sample)]:sample;
            const auto n=p.host_counts.get()[slot];if(n<0 || n>steps)throw std::runtime_error("OCR produced an invalid probability tensor.");
            const auto index=ordered?order[first+static_cast<size_t>(sample)]:first+static_cast<size_t>(sample);
            const auto* tokens=call_tokens(call,sample,p.host_tokens.get(),steps);
            // CTC indices cover the valid crop prefix, not the padded bucket
            // canvas. Match the pinned caller's denominator before projection.
            const auto valid_steps=std::min(steps,static_cast<int>(std::ceil(steps*std::min(width,crops[index].validWidth)/double(width))));
            auto words=decode_recognition_words(crops[index],std::span(tokens,static_cast<size_t>(n)),valid_steps,p.dictionary,parent[index]);
            if(routed && small_for(index) && true){
                float minimum=1,mean=0;for(int j=0;j<n;++j){minimum=std::min(minimum,tokens[j].confidence);mean+=tokens[j].confidence;}if(n)mean/=n;
                const bool low_word=std::any_of(words.begin(),words.end(),[](const Word& w){return w.confidence<.8F;});
                // Numeric signals from fresh Small output, without truth or page identity.
                const bool confidently_blank=n==0 && valid_steps>0 &&
                    crops[index].validWidth>=blank_veto_min_width && tokens[0].confidence>=blank_veto_threshold;
                if(audit_blanks && n==0)audited_blanks.emplace_back(index,tokens[0].confidence);
                const bool doubt=n==0 ? !(blank_veto && confidently_blank) :
                    low_word || minimum<.5F || mean<.95F || n*48.F/std::max(1,crops[index].validWidth)<.12F;
                if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_doubt\",\"rerun\":%s,\"minimum\":%.6f,\"mean\":%.6f,\"tokens\":%d,\"valid_width\":%d,\"height\":%.4f}\n",doubt?"true":"false",minimum,mean,n,crops[index].validWidth,double(height(crops[index])));
                if(doubt){
                    if(retry_batched || retry_parity)retry_order.push_back(index);
                    if(!retry_batched || retry_parity){
                    if(cancelled())return;
                    const auto retry_started=std::chrono::steady_clock::now();
                    const std::array<std::int64_t,4> retry_shape{1,3,48,1024};const auto retry=p.recognizer.bind(retry_shape);
                    gpu::RectifyBatch(image,p.crops.get(),int(first+sample),1,retry.input,1024,p.stream.get());
                    p.recognizer.enqueue(p.stream.get(),2);++result.recognizer_calls;
                    const int rs=int(retry.output_shape[1]),rc=int(retry.output_shape[2]);
                    // Separate host packet: preserve the remaining Small samples and audit identity.
                    std::vector<gpu::Token> retry_tokens(rs);int retry_count{};
                    gpu::DecodeBatch(retry.output,1,rs,rc,p.crops.get(),int(first+sample),1024,p.ids.reserve(rs),p.scores.reserve(rs),p.tokens.reserve(rs),p.counts.reserve(1),p.stream.get());
                    check(cudaMemcpyAsync(&retry_count,p.counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_count");
                    check(cudaMemcpyAsync(retry_tokens.data(),p.tokens.get(),rs*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_tokens");p.stream.wait();
                    if(retry_count<0 || retry_count>rs)throw std::runtime_error("Invalid doubt retry tensor.");
                    words=decode_recognition_words(crops[index],std::span(retry_tokens.data(),size_t(retry_count)),std::min(rs,int(std::ceil(rs*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
                    if(retry_parity)retry_reference[index]=std::vector<gpu::Token>(retry_tokens.begin(),retry_tokens.begin()+retry_count);
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"doubt_retry\",\"ms\":%.6f}\n",elapsed_ms(retry_started));
                }
                    }
            }
            if(ordered)decoded[index]=std::move(words);else publish(index,words,fallback);
        }
        if(p.cache.testing){
        // Test-only rolling identity of every qualified token in ordered batches;
        // both enabled and disabled controls execute the same CPU instrumentation.
        verified::Bytes token_identity;verified::append(token_identity,"OKUTOK01",8);verified::append(token_identity,p.cache.token_identity.data(),32);
        verified::u64(token_identity,samples);verified::u64(token_identity,steps);
        for(int sample=0;sample<samples;++sample){const int n=p.host_counts.get()[call.packed?call.slot_of[static_cast<size_t>(sample)]:sample];verified::u64(token_identity,n);verified::append(token_identity,call_tokens(call,sample,p.host_tokens.get(),steps),size_t(n)*sizeof(gpu::Token));}
        p.cache.token_identity=verified::sha(token_identity);
        }
        if(p.cache.enabled && !recognizer_hit){
            if(cancelled())return;
            verified::Bytes payload;verified::append(payload,p.host_counts.get(),count_ints*sizeof(int));verified::append(payload,p.host_tokens.get(),token_slots*sizeof(gpu::Token));
            p.cache.recognizer.put(recognizer_key,payload);
        }
        if(p.cache.enabled)p.cache.remember(recognizer_proof,recognizer_key);
    }
    if(!retry_order.empty()) {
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
        // Packed Medium retries: the same per-crop R8 retry set, several crops
        // per W1024 row, at most retry_batch_limit rows per call.
        const bool packed_retries=packed && pack_policy.medium && retry_batched && !retry_diagnose;
        if(packed_retries) {
            std::vector<gpu::Quad> retry_quads(retry_order.size());std::vector<int> retry_widths(retry_order.size());
            for(size_t i=0;i<retry_order.size();++i){retry_quads[i]=crops[retry_order[i]];retry_widths[i]=retry_quads[i].validWidth;}
            check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),retry_quads.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_packed_geometry");
            const auto retry_calls=plan_recognizer_calls(retry_widths,0,retry_widths.size(),true,pack_gap,retry_batch_limit,gpu::pack_width,pack_policy.row_crops,
                pack_policy.dense_crops && retry_widths.size()>=static_cast<size_t>(pack_policy.dense_crops)?gpu::pack_width:pack_policy.row_columns);
            for(size_t call_index=0;call_index<retry_calls.size();++call_index) {
                if(cancelled())return;
                const auto& call=retry_calls[call_index];const int count=static_cast<int>(call.count),rows=call.rows();
                const bool pad_retry=fixed_batch && retry_batch_limit==gpu::recognition_batch && rows<=gpu::recognition_batch;
                const int bind_rows=pad_retry?gpu::recognition_batch:rows;
                const std::array<std::int64_t,4> retry_shape{bind_rows,3,48,1024};const auto binding=p.recognizer.bind(retry_shape);
                gpu::RectifyPacked(image,p.crops.get(),call.layout,binding.input,p.stream.get());
                if(bind_rows>rows)check(cudaMemsetAsync(binding.input+static_cast<size_t>(rows)*3*48*1024,0,static_cast<size_t>(bind_rows-rows)*3*48*1024*sizeof(float),p.stream.get()),"retry_packed_pad_rows");
                check(cudaGetLastError(),"retry_packed_rectify");
                unsigned upcoming=pad_retry?2:0;
                if(!pad_retry)for(size_t next=call_index+1;next<retry_calls.size() && upcoming<2 && retry_calls[next].rows()==rows;++next)++upcoming;
                p.recognizer.enqueue(p.stream.get(),upcoming);++result.recognizer_calls;
                const int steps=int(binding.output_shape[1]),classes=int(binding.output_shape[2]);
                if(steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
                const auto slots=size_t(rows)*steps;const auto count_ints=2*static_cast<size_t>(call.layout.slots);
                gpu::DecodePacked(binding.output,steps,classes,call.layout,p.ids.reserve(slots),p.scores.reserve(slots),p.tokens.reserve(slots),p.counts.reserve(count_ints),p.stream.get());
                check(cudaGetLastError(),"retry_packed_decode");
                auto* host_retry_counts=p.host_counts.reserve(count_ints);
                auto* host_retry_tokens=p.host_tokens.reserve(slots);
                check(cudaMemcpyAsync(host_retry_counts,p.counts.get(),count_ints*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"retry_packed_counts");
                check(cudaMemcpyAsync(host_retry_tokens,p.tokens.get(),slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"retry_packed_tokens");p.stream.wait();
                if(diagnostic_trace){
                    int gap_tokens{},columns{};for(int k=0;k<call.layout.slots;++k){gap_tokens+=std::max(0,host_retry_counts[call.layout.slots+k]);columns+=call.layout.slot[k].width;}
                    std::fprintf(diagnostic_output(),"{\"event\":\"packed_call\",\"small\":false,\"retry\":true,\"fallback\":%s,\"rows\":%d,\"crops\":%d,\"crop_columns\":%d,\"gap\":%d,\"gap_tokens\":%d}\n",fallback?"true":"false",rows,count,columns,pack_gap,gap_tokens);
                }
                for(int i=0;i<count;++i){
                    const auto index=retry_order[call.first+i];const int n=host_retry_counts[call.slot_of[static_cast<size_t>(i)]];if(n<0 || n>steps)throw std::runtime_error("Invalid batched retry tensor.");
                    const auto span=std::span(call_tokens(call,i,host_retry_tokens,steps),size_t(n));
                    auto words=decode_recognition_words(crops[index],span,std::min(steps,int(std::ceil(steps*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
                    if(retry_parity)compare_parity(index,words,span);
                    decoded[index]=std::move(words);
                }
            }
        }
        else
        for(size_t first=0;first<retry_order.size();first+=retry_batch_limit) {
            if(cancelled())return;
            const int count=static_cast<int>(std::min<size_t>(retry_batch_limit,retry_order.size()-first));
            std::array<gpu::Quad,8> retry_quads{};for(int i=0;i<count;++i)retry_quads[i]=crops[retry_order[first+i]];
            check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_batch_geometry");
            const bool pad_retry=fixed_batch && !retry_diagnose && retry_batch_limit==gpu::recognition_batch && count<=gpu::recognition_batch;
            const int bind_rows=pad_retry?gpu::recognition_batch:count;
            const std::array<std::int64_t,4> retry_shape{bind_rows,3,48,1024};const auto binding=p.recognizer.bind(retry_shape);
            // Valid slots use main's unchanged rectifier and 1024-pixel canvas.
            // When fixed_batch is active, pad partial retry groups to N=8 with
            // zeroed trailing rows so the recognizer keeps its captured graph.
            gpu::RectifyBatch(image,p.crops.get(),0,count,binding.input,1024,p.stream.get());
            if(bind_rows>count)check(cudaMemsetAsync(binding.input+static_cast<size_t>(count)*3*48*1024,0,static_cast<size_t>(bind_rows-count)*3*48*1024*sizeof(float),p.stream.get()),"retry_pad_rows");
            check(cudaGetLastError(),"retry_batch_rectify");
            DeviceBuffer<float> diagnostic_inputs;
            constexpr size_t sample_elements=3ULL*48*1024;
            if(retry_diagnose)check(cudaMemcpyAsync(diagnostic_inputs.reserve(count*sample_elements),binding.input,count*sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_save_crop_tensors");
            p.recognizer.enqueue(p.stream.get(),(pad_retry || first+retry_batch_limit<retry_order.size())?2:0);++result.recognizer_calls;
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_call\",\"samples\":%d,\"width\":1024}\n",count);
            const int steps=int(binding.output_shape[1]),classes=int(binding.output_shape[2]);const auto slots=size_t(count)*steps;
            gpu::DecodeBatch(binding.output,count,steps,classes,p.crops.get(),0,1024,p.ids.reserve(slots),p.scores.reserve(slots),p.tokens.reserve(slots),p.counts.reserve(count),p.stream.get());
            check(cudaGetLastError(),"retry_batch_decode");
            auto* host_retry_counts=p.host_counts.reserve(static_cast<size_t>(count));
            auto* host_retry_tokens=p.host_tokens.reserve(slots);
            check(cudaMemcpyAsync(host_retry_counts,p.counts.get(),count*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_counts");
            check(cudaMemcpyAsync(host_retry_tokens,p.tokens.get(),slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_tokens");p.stream.wait();
            for(int i=0;i<count;++i){
                const auto index=retry_order[first+i];const int n=host_retry_counts[i];if(n<0 || n>steps)throw std::runtime_error("Invalid batched retry tensor.");
                const auto span=std::span(host_retry_tokens+size_t(i)*steps,size_t(n));
                auto words=decode_recognition_words(crops[index],span,std::min(steps,int(std::ceil(steps*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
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
                if(retry_batched)decoded[index]=std::move(words);
            }
        }
        if(retry_parity)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":%zu,\"text_differences\":%zu,\"confidence_failures\":%zu,\"maximum_confidence_delta\":%.9f,\"maximum_word_delta\":%.9f,\"maximum_token_delta\":%.9f,\"batch\":%d,\"width\":1024}\n",crops.size()-begin,retry_order.size(),text_differences,confidence_failures,maximum_confidence_delta,maximum_word_delta,maximum_token_delta,retry_batch_limit);
        if(ordered)check(cudaMemcpyAsync(p.crops.get(),sorted.data(),sorted.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_restore_geometry");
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
        publish(index,words,fallback);
    }
    };
    mark(&PipelineTiming::detection_ms);
    recognize(0,false);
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
    if(!seam_choices.empty()) {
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
    for(const auto& flat:flat_fallbacks) {
        if(!flat.recognition_retry)continue;
        const auto box=bounds(flat.quad.xy);double covered{};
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
        check(cudaMemcpyAsync(p.crops.get(),crops.data(),crops.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_flat_recognition_fallback_geometry");
        recognize(primary_crops,true);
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
            if(clipped_fragment_of_word(fragment,crop.quad,true,whole,candidates[whole.line].quad,false)) {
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
