// Appearance stage: oriented ink fitting, foreground/peripheral/palette/
// polarity/upright retries, colour sampling, ink masks, and line smoothing.
#include "pipeline_internal.hpp"

namespace okuread::prototype {

void Pipeline::Impl::run_appearance_stage(AnalyzeContext& ctx) {
    auto& p = ctx.p;
    const auto& image = ctx.image;
    const auto masks = ctx.masks;
    const auto& progress = ctx.progress;
    const auto& ink_observe = ctx.ink_observe;
    auto& gpu_timing = ctx.gpu_timing;
    auto& ink_timing = ctx.ink_timing;
    auto& result = ctx.result;
    const auto& candidates = ctx.candidates;
    const bool diagnostic_trace = ctx.opts.diagnostic_trace;
    const bool profile_oriented_ink = ctx.opts.profile_oriented_ink;
    const auto cancelled = [&]() { return ctx.cancelled(); };
    const auto mark = [&](double PipelineTiming::* field) { ctx.mark(field); };

    for(auto& word:result.words)std::copy(word.quad.begin(),word.quad.begin()+4,word.order_edge.begin());
    if(!result.words.empty()) {
        enum InkPass { primary, foreground_retry, peripheral_retry, palette_retry, polarity_retry, upright_refit, ink_passes };
        std::array<int,ink_passes> ink_words{};
        // Ink searches have no detector component or recognition tensor width.
        // Reuse those two private quad slots for a deterministic, disjoint
        // device arena slice. All variants remain live until selection ends.
        size_t mask_cursor=0;
        std::vector<gpu::Quad> overflow_searches;
        const auto upload_searches=[&](std::vector<gpu::Quad>& searches,const char* operation) {
            for(auto& q:searches){
                const auto* xy=q.xy;
                const double w=std::hypot(double(xy[2])-xy[0],double(xy[3])-xy[1]);
                const double h=std::hypot(double(xy[6])-xy[0],double(xy[7])-xy[1]);
                q.componentRoot=-1;q.validWidth=0;
                if(!(w>=1 && h>=1 && std::isfinite(w) && std::isfinite(h)))continue;
                const auto cells=static_cast<size_t>(std::min(32768.0,(std::ceil(w)+1)*(std::ceil(h)+1)));
                const size_t words=sizeof(gpu::SavedInkTile)/sizeof(unsigned)+2*((cells+31)/32);
                if(words>gpu::fit_mask_pool_bytes/sizeof(unsigned)-mask_cursor){
                    q.componentRoot=-2-static_cast<int>(overflow_searches.size());
                    overflow_searches.push_back(q);
                    continue;
                }
                q.componentRoot=static_cast<int>(mask_cursor);q.validWidth=static_cast<int>(words);
                mask_cursor+=words; // header and both bit planes are eight-byte aligned.
            }
            check(cudaMemcpyAsync(p.searches.get(),searches.data(),searches.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),operation);
        };
        const auto fit_ink=[&](InkPass pass,int count,const char* launch_check) {
            if(profile_oriented_ink) {
                ink_words[pass]=count;
                check(cudaEventRecord(ink_timing.events[2*pass],p.stream.get()),"oriented_ink_begin");
            }
            gpu::InkFits(image,p.searches.get(),p.crops.get(),count,p.colors.get(),p.fits.get(),p.stream.get(),p.fit_mask_pool.get());
            check(cudaGetLastError(),launch_check);
            if(profile_oriented_ink)
                check(cudaEventRecord(ink_timing.events[2*pass+1],p.stream.get()),"oriented_ink_end");
        };
        progress("Measuring source colors and fitting source ink");std::vector<gpu::Quad> original(result.words.size()),search(result.words.size());
        const bool skip_outline_palette=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_NO_OUTLINE_PALETTE");
        for(size_t i=0;i<result.words.size();++i) {
            std::copy(result.words[i].quad.begin(),result.words[i].quad.end(),original[i].xy);
            std::copy(result.words[i].search_quad.begin(),result.words[i].search_quad.end(),search[i].xy);
            if(result.words[i].reading_fallback)gpu::SetSearchFlags(search[i],gpu::strict_foreground_fit);
            if(!source_detached_marks(result.words[i].text))gpu::AddSearchFlags(search[i],gpu::no_detached_ink_fit);
            const auto& text=result.words[i].text;
            if(simple_letter_run(text)) {
                if(result.words[i].tracked_letters)gpu::AddSearchFlags(search[i],gpu::tracked_letter_fit);
                const auto quote=text.find(char(0x27));
                gpu::AddSearchFlags(search[i],gpu::LetterRunFlags(static_cast<int>(text.size()),
                    quote!=std::string::npos?static_cast<int>(quote+1):0,text.back()=='!'));
            }
            if(skip_outline_palette)gpu::AddSearchFlags(search[i],gpu::test_skip_outline_palette);
        }
        // The foreground-band retry and the peripheral retry depend on the
        // primary fit only through host decisions; their GPU inputs (search
        // flags, original pixels, measured palette) are known up front. Fit
        // both variants speculatively in the primary launch for words with
        // the word-only retry authority, then apply the unchanged decisions
        // to those precomputed fits. A private switch keeps the sequential
        // passes; a large speculative set also falls back to them.
        const auto ink_started=std::chrono::steady_clock::now();
        const auto n=static_cast<int>(result.words.size());
        std::vector<size_t> speculative;std::vector<int> speculative_slot(result.words.size(),-1);
        if(!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_SEQUENTIAL_INK")))
            for(size_t i=0;i<result.words.size();++i)if(unwarped_ink_retry_word(result.words[i]))speculative.push_back(i);
        if(speculative.size()>speculative_ink_limit || result.words.size()+2*speculative.size()>maximum_words)speculative.clear();
        for(size_t j=0;j<speculative.size();++j) {
            const auto i=speculative[j];speculative_slot[i]=static_cast<int>(j);
            search.push_back(search[i]);gpu::AddSearchFlags(search.back(),gpu::foreground_band_fit|gpu::strict_foreground_fit);original.push_back(original[i]);
        }
        for(const auto i:speculative) {
            search.push_back(search[i]);gpu::AddSearchFlags(search.back(),gpu::strict_foreground_fit|gpu::foreground_band_fit|gpu::peripheral_scene_fit);original.push_back(original[i]);
        }
        const auto total=static_cast<int>(search.size()),band_base=n,peripheral_base=n+static_cast<int>(speculative.size());
        check(cudaMemcpyAsync(p.crops.get(),original.data(),original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_word_geometry");
        upload_searches(search,"upload_source_search_geometry");
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[0],p.stream.get()),"profile_colors_begin");
        // Speculative entries measure their own (identical) quads: the colour
        // kernel reads only geometry and the private outline-test bit, which
        // every variant inherits from the primary search flags.
        gpu::LineColors(image,p.searches.get(),total,p.colors.get(),p.stream.get());
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[1],p.stream.get()),"profile_ink_begin");
        fit_ink(primary,total,"source_color_ink_kernels");
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[2],p.stream.get()),"profile_ink_end");
        check(cudaMemcpyAsync(p.host_colors.get(),p.colors.get(),result.words.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_word_colors");
        check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),static_cast<size_t>(total)*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_source_ink_metadata");p.stream.wait();
        if(cancelled())return;
        const std::vector<gpu::OrientedFit> speculative_fits(p.host_fits.get()+n,p.host_fits.get()+total);
        search.resize(result.words.size());original.resize(result.words.size());
        const double primary_ink_ms=elapsed_ms(ink_started);
        if(diagnostic_trace){float colors{},ink{};
            check(cudaEventElapsedTime(&colors,gpu_timing.events[0],gpu_timing.events[1]),"profile_colors_elapsed");
            check(cudaEventElapsedTime(&ink,gpu_timing.events[1],gpu_timing.events[2]),"profile_ink_elapsed");
            std::fprintf(diagnostic_output(),"{\"event\":\"ink_kernel_profile\",\"colors_ms\":%.6f,\"ink_ms\":%.6f,\"words\":%d,\"speculative_words\":%zu}\n",colors,ink,n,speculative.size());
        }
        // A complete fit may be refused by unrelated crop-edge scene color.
        // Retry only that diagnosed condition, with original authority/colours
        // and explicit foreground sampling. Incomplete/curved/uncertain words
        // retain their original result; a failed retry changes nothing.
        std::vector<gpu::OrientedFit> final_fits(p.host_fits.get(),p.host_fits.get()+n);
        std::vector<bool> recovered_fit(result.words.size());
        std::vector<size_t> retry_indices;std::vector<gpu::Quad> retry_search,retry_original;std::vector<gpu::Colors> retry_colors;
        for(size_t i=0;i<result.words.size();++i) {
            const auto& word=result.words[i];const auto& fit=p.host_fits.get()[i];
            if(fit.reason!=gpu::OrientedFitReason::UnanchoredInk || !fit.propagationComplete || fit.fitted ||
               !unwarped_ink_retry_authority(word,p.host_colors.get()[i]))continue;
            retry_indices.push_back(i);retry_search.push_back(search[i]);gpu::AddSearchFlags(retry_search.back(),gpu::foreground_band_fit|gpu::strict_foreground_fit);
            retry_original.push_back(original[i]);retry_colors.push_back(p.host_colors.get()[i]);
        }
        // Every retry candidate holds the word-only authority, so it is either
        // speculated or the whole set ran without speculation.
        const bool speculated=!speculative.empty();const size_t retry_indices_count=retry_indices.size();
        const auto pass_started=std::chrono::steady_clock::now();
        std::vector<size_t> peripheral_indices;
        if(!retry_indices.empty()) {
            final_fits.assign(p.host_fits.get(),p.host_fits.get()+n);
            std::vector<gpu::OrientedFit> retry_fits(retry_indices.size());
            if(speculated) {
                for(size_t j=0;j<retry_indices.size();++j){const auto slot=speculative_slot[retry_indices[j]];if(slot<0)throw std::logic_error("Ink retry lacks its speculative fit.");retry_fits[j]=speculative_fits[static_cast<size_t>(slot+band_base-n)];}
            } else {
            const auto m=static_cast<int>(retry_indices.size());
            upload_searches(retry_search,"retry_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"retry_color_metadata");
            fit_ink(foreground_retry,m,"retry_source_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"retry_fit_metadata");p.stream.wait();
            if(cancelled())return;
            std::copy(p.host_fits.get(),p.host_fits.get()+m,retry_fits.begin());
            }
            for(size_t j=0;j<retry_indices.size();++j) {
                const auto& fit=retry_fits[j];const auto index=retry_indices[j];
                if(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted){final_fits[index]=fit;recovered_fit[index]=true;}
                else if(can_retry_peripheral_ink(result.words[index],p.host_colors.get()[index],final_fits[index],fit))peripheral_indices.push_back(index);
            }
        }
        const double retry_ink_ms=elapsed_ms(pass_started);const auto peripheral_started=std::chrono::steady_clock::now();
        if(!peripheral_indices.empty()) {
            std::vector<gpu::OrientedFit> peripheral_fits(peripheral_indices.size());
            if(speculated) {
                for(size_t j=0;j<peripheral_indices.size();++j){const auto slot=speculative_slot[peripheral_indices[j]];if(slot<0)throw std::logic_error("Peripheral ink retry lacks its speculative fit.");peripheral_fits[j]=speculative_fits[static_cast<size_t>(slot+peripheral_base-n)];}
            } else {
            retry_search.clear();retry_original.clear();retry_colors.clear();
            for(const auto index:peripheral_indices) {
                retry_search.push_back(search[index]);
                gpu::AddSearchFlags(retry_search.back(),gpu::strict_foreground_fit|gpu::foreground_band_fit|gpu::peripheral_scene_fit);
                retry_original.push_back(original[index]);retry_colors.push_back(p.host_colors.get()[index]);
            }
            const auto m=static_cast<int>(peripheral_indices.size());
            upload_searches(retry_search,"peripheral_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"peripheral_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"peripheral_color_metadata");
            fit_ink(peripheral_retry,m,"peripheral_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),peripheral_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"peripheral_fit_metadata");p.stream.wait();
            if(cancelled())return;
            std::copy(p.host_fits.get(),p.host_fits.get()+m,peripheral_fits.begin());
            }
            for(size_t j=0;j<peripheral_indices.size();++j) {
                const auto& fit=peripheral_fits[j];
                if(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted){final_fits[peripheral_indices[j]]=fit;recovered_fit[peripheral_indices[j]]=true;}
            }
        }
        const double peripheral_ink_ms=elapsed_ms(peripheral_started);const auto palette_started=std::chrono::steady_clock::now();
        // Recovered words can support their line's appearance, too. This
        // measurement never changes recognition or supplies geometry authority.
        std::vector<bool> palette_confirmation_required(result.words.size());
        const bool refuse_palette_measurement=verified::flag(L"OKUREAD_TEST_PALETTE_MEASUREMENT_REFUSAL") && on_isolated_test_desktop();
        const bool refuse_palette_fit=verified::flag(L"OKUREAD_TEST_PALETTE_FIT_REFUSAL") && on_isolated_test_desktop();
        unsigned refused_measurements{},refused_fits{};
        const auto palette_windows=line_palette_windows(result.words,{p.host_colors.get(),result.words.size()},final_fits);
        if(!palette_windows.empty()) {
            std::vector<gpu::Quad> windows;for(const auto& item:palette_windows)windows.push_back(item.quad);
            std::vector<gpu::Colors> measured(palette_windows.size());
            check(cudaMemcpyAsync(p.searches.get(),windows.data(),windows.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_window_metadata");
            gpu::LineColors(image,p.searches.get(),static_cast<int>(windows.size()),p.colors.get(),p.stream.get());
            check(cudaMemcpyAsync(measured.data(),p.colors.get(),measured.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"line_palette_color_metadata");p.stream.wait();
            if(cancelled())return;
            retry_indices.clear();retry_search.clear();retry_original.clear();retry_colors.clear();
            for(size_t j=0;j<palette_windows.size();++j) {
                const auto index=palette_windows[j].index;const auto& word=result.words[index];
                if(!word.geometry_valid)palette_confirmation_required[index]=true;
                if(refuse_palette_measurement && !word.geometry_valid && word.independently_qualified_rectangle){++refused_measurements;continue;}
                if(!measured_line_palette(measured[j],palette_windows[j]) || word.reading_fallback)continue;
                retry_indices.push_back(j);retry_search.push_back(palette_windows[j].quad);gpu::AddSearchFlags(retry_search.back(),gpu::SearchFlags(search[index])|gpu::foreground_band_fit|gpu::strict_foreground_fit);
                retry_original.push_back(original[index]);retry_colors.push_back(measured[j]);
            }
            if(!retry_indices.empty()) {
                const auto m=static_cast<int>(retry_indices.size());
                upload_searches(retry_search,"line_palette_search_metadata");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_original_metadata");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_measured_metadata");
                fit_ink(palette_retry,m,"line_palette_ink_kernel");
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"line_palette_fit_metadata");p.stream.wait();
                if(cancelled())return;
                for(size_t k=0;k<retry_indices.size();++k) {
                    const auto j=retry_indices[k],index=palette_windows[j].index;const auto& fit=p.host_fits.get()[k];
                    auto measured_word=result.words[index];std::copy(std::begin(palette_windows[j].quad.xy),std::end(palette_windows[j].quad.xy),measured_word.search_quad.begin());
                    if(!complete_line_palette_fit(measured_word,fit,palette_windows[j]))continue;
                    if(refuse_palette_fit && !result.words[index].geometry_valid && result.words[index].independently_qualified_rectangle){++refused_fits;continue;}
                    result.words[index].search_quad=measured_word.search_quad;
                    final_fits[index]=fit;p.host_colors.get()[index]=measured[j];recovered_fit[index]=true;
                    palette_confirmation_required[index]=false;
                }
            }
        }
        // Outlined display text (white letters in a black outline, as on meme
        // captions) over a bright picture: the colour pass can measure the
        // letters' white fill as the paper and their outline as the ink, and
        // the outline-rescue pass cannot tell that fill from paper this bright.
        // The dark fit then either shrinks to about half the line or spans the
        // outline (owner screenshots 2026-12-03), and the text is drawn thin
        // and dark. Refit such large words once with the two colours swapped,
        // and count the tall light regions their dark ink encloses (each
        // outlined letter has its own fill; plain dark text has only its
        // counters). Adopt a complete swapped fit that shows enough fills for
        // its text, or one that is clearly taller and no narrower than a
        // shrunken dark fit.
        unsigned polarity_tried{},polarity_adopted{};
        if(!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_NO_POLARITY_RETRY"))) {
            retry_indices.clear();retry_search.clear();retry_original.clear();retry_colors.clear();
            std::vector<double> retry_band;std::vector<int> retry_tall;
            std::vector<bool> expanded_retry;
            std::vector<unsigned> words_in_line(candidates.size());
            for(const auto& word:result.words)++words_in_line[word.line];
            const auto luma=[](const int rgb[3]){return (77*rgb[0]+150*rgb[1]+29*rgb[2])/256;};
            for(size_t i=0;i<result.words.size() && retry_indices.size()<maximum_ink_masks;++i) {
                const auto& word=result.words[i];const auto& fit=final_fits[i];const auto& c=p.host_colors.get()[i];
                if(recovered_fit[i] || word.from_curve || c.valid!=1 || c.has_outline==1 || luma(c.foreground)>80 || luma(c.background)<224)continue;
                if(!fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted)continue;
                const auto& s=word.search_quad;
                const double band=std::hypot(double(s[6])-s[0],double(s[7])-s[1]);
                if(!std::isfinite(band) || band<32)continue;
                gpu::Colors swapped=c;
                for(int k=0;k<3;++k){swapped.foreground[k]=c.background[k];swapped.background[k]=c.foreground[k];swapped.outline[k]=0;}
                swapped.outline_width=0;
                // The swapped ink is the letters' fill: bound it by fill-
                // coloured cells in its dominant band, and let no picture
                // patch touching the outline veto it (outline_fill_fit).
                retry_indices.push_back(i);retry_search.push_back(search[i]);gpu::AddSearchFlags(retry_search.back(),gpu::foreground_band_fit|gpu::strict_foreground_fit|gpu::outline_fill_fit);
                retry_original.push_back(original[i]);retry_colors.push_back(swapped);retry_band.push_back(band);
                // A fill spans most of its letter: at least 62% of the dark fit's height.
                retry_tall.push_back(static_cast<int>(std::ceil(.62*(fit.v1-fit.v0))));
                expanded_retry.push_back(false);
                if(retry_indices.size()<maximum_ink_masks && words_in_line[word.line]==1 && !word.needs_verification)
                    if(const auto wide=outline_edge_search(word,candidates[word.line].quad)) {
                        auto extended=retry_search.back();
                        std::copy(wide->begin(),wide->end(),extended.xy);
                        const auto tall=retry_tall.back();
                        retry_indices.push_back(i);retry_search.push_back(extended);
                        retry_original.push_back(original[i]);retry_colors.push_back(swapped);
                        retry_band.push_back(band);retry_tall.push_back(tall);expanded_retry.push_back(true);
                    }
            }
            if(!retry_indices.empty()) {
                const auto m=static_cast<int>(retry_indices.size());polarity_tried=static_cast<unsigned>(m);
                upload_searches(retry_search,"polarity_search_metadata");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"polarity_original_metadata");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"polarity_color_metadata");
                check(cudaMemcpyAsync(p.ink_fill_offsets.get(),retry_tall.data(),retry_tall.size()*sizeof(int),cudaMemcpyHostToDevice,p.stream.get()),"polarity_fill_heights");
                fit_ink(polarity_retry,m,"polarity_ink_kernel");
                gpu::OutlineFills(image,p.searches.get(),p.colors.get(),m,p.ink_fill_offsets.get(),p.stream.get());
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"polarity_fit_metadata");
                check(cudaMemcpyAsync(p.host_ink_fill_offsets.get(),p.ink_fill_offsets.get(),retry_indices.size()*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"polarity_fill_counts");p.stream.wait();
                if(cancelled())return;
                for(size_t k=0;k<retry_indices.size();++k) {
                    const auto i=retry_indices[k];const auto& fit=p.host_fits.get()[k];const auto& old=final_fits[i];
                    const int fills=p.host_ink_fill_offsets.get()[k],required=outline_fills_required(result.words[i].text);
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"polarity_word\",\"band\":%.3f,\"old\":[%.3f,%.3f,%.3f,%.3f],\"new\":[%.3f,%.3f,%.3f,%.3f],\"fitted\":%d,\"complete\":%d,\"reason\":%d,\"tall\":%d,\"fills\":%d,\"required\":%d}\n",
                        retry_band[k],old.u0,old.u1,old.v0,old.v1,fit.u0,fit.u1,fit.v0,fit.v1,fit.fitted,fit.propagationComplete,int(fit.reason),retry_tall[k],fills,required);
                    if(!fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted || fit.v1-fit.v0<.5*retry_band[k])continue;
                    const bool shrunk=old.v1-old.v0<=.7*retry_band[k] && fit.v1-fit.v0>=1.25*(old.v1-old.v0) && fit.u1-fit.u0>=.9*(old.u1-old.u0);
                    const bool outlined=fills>=required && fit.u1-fit.u0>=.8*(old.u1-old.u0);
                    if(expanded_retry[k]) {
                        // The first fit must already have verified the light
                        // text. Expand only at a clipped edge, with a new
                        // source proof and a materially wider foreground.
                        const double old_width=width(search[i]);
                        if(!recovered_fit[i] || !outlined || (old.u0>1 && old.u1<old_width-1) ||
                           fit.u1-fit.u0<old.u1-old.u0+2)continue;
                        std::copy(std::begin(retry_search[k].xy),std::end(retry_search[k].xy),result.words[i].search_quad.begin());
                    }else {
                        if(!shrunk && !outlined)continue;
                        ++polarity_adopted;
                    }
                    final_fits[i]=fit;p.host_colors.get()[i]=retry_colors[k];recovered_fit[i]=true;
                }
            }
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"polarity_retry\",\"tried\":%u,\"adopted\":%u}\n",polarity_tried,polarity_adopted);
        }
        // Upright refit of near-flat tilted fits (see upright_refit_candidate).
        // One batched launch; only geometry for drawing can change. Recognition,
        // colours and every gate below see an ordinary complete fit.
        const auto upright_started=std::chrono::steady_clock::now();
        std::vector<size_t> upright_indices;std::vector<gpu::Quad> upright_search,upright_original;std::vector<gpu::Colors> upright_colors;
        std::vector<std::array<double,8>> upright_tilted;
        // Off by default: on busy pages its extra launch and stream wait cost
        // about 9 ms of ink stage for no measured placement gain (council
        // placement review). Private research switch only.
        if(verified::flag(L"OKUREAD_TEST_UPRIGHT_REFIT"))for(size_t i=0;i<result.words.size();++i) {
            const auto& word=result.words[i];const auto& fit=final_fits.empty()?p.host_fits.get()[i]:final_fits[i];
            // Retry, peripheral and palette fits carry stricter flags and gates of
            // their own; they keep their fit.
            if(recovered_fit[i] || word.from_curve || word.reading_fallback || !fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted)continue;
            const auto tilted=fitted_quad(word.search_quad,fit);
            if(!upright_refit_candidate(tilted))continue;
            {
                // Never let a smaller upright box escape a mask its tilted fit touches.
                auto probe=word;for(int k=0;k<8;++k)probe.quad[k]=static_cast<float>(tilted[k]);
                if(overlaps_privacy(probe,masks))continue;
            }
            const auto upright=[&](const float* q){
                const double cx=(q[0]+q[2]+q[4]+q[6])*.25,cy=(q[1]+q[3]+q[5]+q[7])*.25;
                const double w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
                const double l=std::max(0.0,cx-w*.5),r=std::min(double(image.width),cx+w*.5),t=std::max(0.0,cy-h*.5),b=std::min(double(image.height),cy+h*.5);
                gpu::Quad out{};const float xy[8]{float(l),float(t),float(r),float(t),float(r),float(b),float(l),float(b)};std::copy(std::begin(xy),std::end(xy),out.xy);
                return out;
            };
            auto s=upright(word.search_quad.data());gpu::SetSearchFlags(s,gpu::SearchFlags(search[i]));
            const auto o=original[i];
            if(s.xy[2]-s.xy[0]<1 || s.xy[5]-s.xy[1]<1)continue;
            upright_indices.push_back(i);upright_search.push_back(s);upright_original.push_back(o);upright_colors.push_back(p.host_colors.get()[i]);upright_tilted.push_back(tilted);
        }
        unsigned upright_adopted{};
        if(!upright_indices.empty()) {
            if(final_fits.empty())final_fits.assign(p.host_fits.get(),p.host_fits.get()+result.words.size());
            const auto m=static_cast<int>(upright_indices.size());
            upload_searches(upright_search,"upright_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),upright_original.data(),upright_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upright_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),upright_colors.data(),upright_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"upright_color_metadata");
            fit_ink(upright_refit,m,"upright_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),upright_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"upright_fit_metadata");p.stream.wait();
            if(cancelled())return;
            for(size_t k=0;k<upright_indices.size();++k) {
                const auto i=upright_indices[k];const auto fit=p.host_fits.get()[k];
                std::array<float,8> q{};std::copy(std::begin(upright_search[k].xy),std::end(upright_search[k].xy),q.begin());
                if(!prefer_upright_fit(final_fits[i],upright_tilted[k],fit,fitted_quad(q,fit),upright_search[k].xy[5]-upright_search[k].xy[1]))continue;
                result.words[i].search_quad=q;final_fits[i]=fit;++upright_adopted;
            }
        }
        // When trial evidence fills the fixed arena, replay geometry only for
        // selected overflow fits, preserving all measurements with one growth
        // per word and keeping rejected variants out of that work.
        if(!overflow_searches.empty()){
            std::vector<size_t> selected;
            retry_search.clear();retry_original.clear();retry_colors.clear();
            for(size_t i=0;i<final_fits.size();++i){
                const int slot=final_fits[i].maskOffset;
                if(slot>=-1)continue;
                selected.push_back(i);retry_search.push_back(overflow_searches.at(static_cast<size_t>(-2-slot)));
                retry_original.push_back(original[i]);retry_colors.push_back(p.host_colors.get()[i]);
            }
            if(!selected.empty()){
                const auto count=selected.size();
                check(cudaMemcpyAsync(p.searches.get(),retry_search.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_searches");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_geometry");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),count*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_colors");
                gpu::InkFits(image,p.searches.get(),p.crops.get(),static_cast<int>(count),p.colors.get(),p.fits.get(),p.stream.get());
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),count*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"overflow_selected_measurements");
                p.stream.wait();if(cancelled())return;
                for(size_t j=0;j<count;++j)final_fits[selected[j]]=p.host_fits.get()[j];
            }
        }
        if(profile_oriented_ink) {
            // Each pass already waited for its bounded metadata readback.
            std::array<float,ink_passes> ms{};
            for(unsigned pass=0;pass<ink_passes;++pass)
                if(ink_words[pass])
                    check(cudaEventElapsedTime(&ms[pass],ink_timing.events[2*pass],ink_timing.events[2*pass+1]),
                          "oriented_ink_elapsed");
            const double total_ms=std::accumulate(ms.begin(),ms.end(),0.0);
            std::fprintf(diagnostic_output(),
                "{\"event\":\"oriented_ink_timing\",\"words\":%d,\"speculative_words\":%zu,\"total_ms\":%.6f,"
                "\"primary\":[%d,%.6f],\"foreground_retry\":[%d,%.6f],\"peripheral_retry\":[%d,%.6f],"
                "\"palette_retry\":[%d,%.6f],\"polarity_retry\":[%d,%.6f],\"upright_refit\":[%d,%.6f]}\n",n,speculative.size(),total_ms,
                ink_words[primary],ms[primary],ink_words[foreground_retry],ms[foreground_retry],
                ink_words[peripheral_retry],ms[peripheral_retry],ink_words[palette_retry],ms[palette_retry],
                ink_words[polarity_retry],ms[polarity_retry],ink_words[upright_refit],ms[upright_refit]);
        }
        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"upright_refit_profile\",\"candidates\":%zu,\"adopted\":%u,\"ms\":%.6f}\n",upright_indices.size(),upright_adopted,elapsed_ms(upright_started));
        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"ink_pass_profile\",\"speculated\":%s,\"primary_ms\":%.6f,\"retry_words\":%zu,\"retry_ms\":%.6f,\"peripheral_words\":%zu,\"peripheral_ms\":%.6f,\"palette_windows\":%zu,\"palette_ms\":%.6f}\n",speculated?"true":"false",primary_ink_ms,retry_indices_count,retry_ink_ms,peripheral_indices.size(),peripheral_ink_ms,palette_windows.size(),elapsed_ms(palette_started));
        for(size_t i=0;i<result.words.size();++i) {
            auto& word=result.words[i];word.colors=p.host_colors.get()[i];const auto fit=final_fits.empty()?p.host_fits.get()[i]:final_fits[i];
            if(word.colors.valid<0 || word.colors.valid>1 || word.colors.has_outline<0 || word.colors.has_outline>1 ||
               word.colors.outline_width<0 || word.colors.outline_width>4 || static_cast<unsigned>(fit.reason)>6)
                throw std::runtime_error("Source color/geometry metadata is invalid.");
            for(int c=0;c<3;++c)if(word.colors.foreground[c]<0 || word.colors.foreground[c]>255 || word.colors.background[c]<0 || word.colors.background[c]>255 ||
                                   word.colors.outline[c]<0 || word.colors.outline[c]>255)
                throw std::runtime_error("Source color metadata is outside its range.");
            ++result.ink_fit_reasons[static_cast<unsigned>(fit.reason)];if(fit.fitted)++result.ink_gpu_fitted;
            word.fit_reason=static_cast<std::uint8_t>(fit.reason);
            if(fit.fitted && fit.propagationComplete && (word.geometry_valid || !word.from_curve)) {
                const auto& q=word.search_quad;const auto w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
                // CPU/GPU hypot may differ by a final double ULP. Accept only
                // a sub-micro-pixel numeric excess, then constrain to the exact
                // local frame; this never clamps or invents a curved mapping.
                constexpr double epsilon=1e-6;
                if(w>0 && h>0 && fit.u0>=-epsilon && fit.u1<=w+epsilon && fit.v0>=-epsilon && fit.v1<=h+epsilon && fit.u1>fit.u0 && fit.v1>fit.v0) {
                    for(int k=0;k<4;++k) { const double u=std::clamp(k==0||k==3?fit.u0:fit.u1,0.0,w)/w,v=std::clamp(k<2?fit.v0:fit.v1,0.0,h)/h;
                        word.quad[k*2]=static_cast<float>(q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v);
                        word.quad[k*2+1]=static_cast<float>(q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v); }
                    word.ink_fitted=true;++result.ink_fitted;
                }
            }
            if(!word.ink_fitted)word.geometry_valid=false;
            if(word.reading_fallback)word.geometry_valid=qualified_flat_fallback(word,fit,image.width,image.height);
            else if(!word.geometry_valid && word.independently_qualified_rectangle && !word.from_curve && !palette_confirmation_required[i])
                // An unrelated refused ribbon must not permanently veto a
                // separately recognized rectangle with a complete qualified
                // fit in the original pixels. Never promote a warped word.
                word.geometry_valid=qualified_unwarped_ink(word,fit,image.width,image.height);
            if(word.from_curve)++result.curved_words;if(!word.geometry_valid)++result.geometry_refusals;
        }
        // Decision 0026: how flat the paper is around each word's exported box, and
        // (round 8) the seeded ink mask inside that box. One bounded launch each over
        // the final boxes, into buffers that are free again here, and one wait.
        // Round 9: the mask's rectangle is the box padded by a few pixels; the ring
        // runs first so the mask knows flat paper; the per-pixel fills of the words
        // on paper that is not flat come back with the records, in the same wait.
        const bool ink_masks=!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_INK_MASK_OFF"));
        // Private A/B of the round 9 cover parts: no padding, no per-pixel fill.
        const bool cover_pad_off=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_COVER_PAD_OFF");
        const bool cover_fill_off=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_COVER_FILL_OFF");
        if(!result.words.empty()) {
            const auto ring_started=std::chrono::steady_clock::now();
            std::vector<gpu::Quad> boxes(result.words.size());std::vector<gpu::Colors> papers(result.words.size());
            std::vector<gpu::InkMaskRequest> mask_requests;std::size_t mask_state{},mask_output{},fill_copy{};
            for(size_t i=0;i<result.words.size();++i) {
                const auto& word=result.words[i];papers[i]=word.colors;
                boxes[i].validWidth=word.geometry_valid && word.ink_fitted;
                const auto geometry=bounded_reading_geometry(word.quad,image.width,image.height);
                if(!geometry){papers[i].valid=0;continue;}
                const auto& q=geometry->quad;float left=q[0],top=q[1],right=left,bottom=top;
                for(int k=1;k<4;++k){left=std::min(left,q[2*k]);top=std::min(top,q[2*k+1]);right=std::max(right,q[2*k]);bottom=std::max(bottom,q[2*k+1]);}
                // The native export's own pixel box (snapshot_native.hpp).
                const float box[4]{static_cast<float>(std::ceil(double(left)-.5)),static_cast<float>(std::ceil(double(top)-.5)),
                                   static_cast<float>(std::ceil(double(right)-.5)),static_cast<float>(std::ceil(double(bottom)-.5))};
                std::copy(std::begin(box),std::end(box),boxes[i].xy);
                // Masks for words with measured colours only, inside fixed bounds; a
                // word past them keeps no mask and the cover falls back to round 7's.
                const int bx=static_cast<int>(box[0]),by=static_cast<int>(box[1]),bw=static_cast<int>(box[2])-bx,bh=static_cast<int>(box[3])-by;
                const auto& measured=final_fits[i];
                // The fixed arena can fill on dense pages. The immediate fit still
                // supplies all numeric measurements; it cannot export a mask.
                if((measured.maskOffset<0 && measured.sampleStep>0) || !ink_masks || word.colors.valid!=1 || bw<2 || bh<2 || mask_requests.size()>=maximum_ink_masks)continue;
                // Round 9: anti-aliasing and an outline can reach past a tight box,
                // and a detector box that was not fitted to the ink can cut a letter;
                // the rectangle is the box plus a tenth of its height (2 to 6 pixels;
                // a fifth plus 2, at most 16, when not fitted) and the outline width,
                // inside the image.
                const int outline=word.colors.has_outline==1?std::clamp(word.colors.outline_width,0,4):0;
                const bool fitted=word.ink_fitted && word.geometry_valid;
                const int pad=cover_pad_off?0:(fitted?std::clamp(bh/10+1,2,6):std::clamp(bh/5+2,3,16))+outline;
                const int rx=std::max(0,bx-pad),ry=std::max(0,by-pad);
                const int rw=std::min(static_cast<int>(image.width),bx+bw+pad)-rx,rh=std::min(static_cast<int>(image.height),by+bh+pad)-ry;
                if(rw<bw || rh<bh || rw>static_cast<int>(InkCover::maximum_side) || rh>static_cast<int>(InkCover::maximum_side) ||
                   static_cast<std::size_t>(rw)*rh>InkCover::maximum_area)continue;
                int cell=std::clamp((bh+2)/4,3,12);
                const auto cells=[&]{return ((rw+cell-1)/cell)*((rh+cell-1)/cell);};
                while(cells()>gpu::ink_mask_max_cells)++cell;
                const std::size_t area=static_cast<std::size_t>(rw)*rh,record=InkCover::header_bytes+static_cast<std::size_t>((rw+7)/8)*rh+static_cast<std::size_t>(cells())*3;
                if(cell>static_cast<int>(InkCover::maximum_cell) || mask_state+area>ink_mask_state_bytes || mask_output+record>ink_mask_output_bytes)continue;
                mask_requests.push_back({rx,ry,rw,rh,cell,static_cast<int>(mask_state),static_cast<int>(mask_output),static_cast<int>(i),measured.maskOffset,
                                         bx-rx,by-ry,bw,bh,static_cast<int>(flat_paper_limit)});
                mask_state+=area;mask_output+=(record+3)&~std::size_t{3};
            }
            check(cudaMemcpyAsync(p.searches.get(),boxes.data(),boxes.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"paper_ring_boxes");
            check(cudaMemcpyAsync(p.colors.get(),papers.data(),papers.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"paper_ring_colors");
            check(cudaMemcpyAsync(p.fits.get(),final_fits.data(),final_fits.size()*sizeof(gpu::OrientedFit),cudaMemcpyHostToDevice,p.stream.get()),"selected_fit_geometry");
            gpu::FinishInkFits(image,p.searches.get(),static_cast<int>(final_fits.size()),p.colors.get(),p.fits.get(),p.fit_mask_pool.get(),p.stream.get());
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),final_fits.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"selected_fit_measurements");
            // The ring writes `valid` (the paper spread); round 9: it runs first, so
            // the ink mask, which reads the palette and outline, also reads the spread.
            gpu::PaperRings(image,p.searches.get(),static_cast<int>(boxes.size()),p.colors.get(),p.stream.get());
            if(!mask_requests.empty()) {
                check(cudaMemcpyAsync(p.ink_mask_requests.get(),mask_requests.data(),mask_requests.size()*sizeof(gpu::InkMaskRequest),cudaMemcpyHostToDevice,p.stream.get()),"ink_mask_requests");
                gpu::InkMasks(image,p.ink_mask_requests.get(),static_cast<int>(mask_requests.size()),p.colors.get(),p.ink_mask_state.get(),p.ink_mask_output.get(),p.stream.get(),p.fit_mask_pool.get());
                check(cudaMemcpyAsync(p.host_ink_mask_output.get(),p.ink_mask_output.get(),mask_output,cudaMemcpyDeviceToHost,p.stream.get()),"ink_mask_records");
                if(!cover_fill_off) {
                    // A masked pixel count never passes its rectangle, so this bounds the copy.
                    std::size_t bound{};int tallest{};
                    for(const auto& request:mask_requests){bound+=3ULL*request.width*request.height;tallest=std::max(tallest,request.height);}
                    fill_copy=std::min(bound,ink_fill_packed_bytes);
                    gpu::InkFills(image,p.ink_mask_requests.get(),static_cast<int>(mask_requests.size()),(tallest+3)/4,p.colors.get(),p.ink_mask_output.get(),
                                  p.ink_fill_offsets.get(),p.ink_fill_packed.get(),static_cast<int>(ink_fill_packed_bytes),p.stream.get());
                    check(cudaMemcpyAsync(p.host_ink_fill_offsets.get(),p.ink_fill_offsets.get(),mask_requests.size()*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"ink_fill_offsets");
                    check(cudaMemcpyAsync(p.host_ink_fill_packed.get(),p.ink_fill_packed.get(),fill_copy,cudaMemcpyDeviceToHost,p.stream.get()),"ink_fill_records");
                }
            }
            check(cudaMemcpyAsync(papers.data(),p.colors.get(),papers.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"paper_ring_metadata");
            p.stream.wait();
            const double masks_ms=elapsed_ms(ring_started);
            if(cancelled())return;
            std::copy_n(p.host_fits.get(),final_fits.size(),final_fits.begin());
            for(size_t i=0;i<result.words.size();++i){
                auto& word=result.words[i];const auto& fit=final_fits[i];
                if(word.geometry_valid && word.ink_fitted && !word.from_curve && fit.letters.count==word.text.size())
                    word.letters=fit.letters;
                if(word.geometry_valid && word.ink_fitted && fit.coreRgb) {
                    word.seeded_core=true;
                    for(int ch=0;ch<3;++ch) {
                        const int shift=(2-ch)*8;
                        word.colors.foreground[ch]=(fit.coreRgb>>shift)&255;
                        if(fit.rimRgb)word.colors.outline[ch]=(fit.rimRgb>>shift)&255;
                    }
                }
                if(ink_observe)ink_observe(word,fit);
            }
            for(size_t i=0;i<result.words.size();++i) {
                if(papers[i].valid<0 || papers[i].valid>255)throw std::runtime_error("Paper metadata is outside its range.");
                result.words[i].paper_spread=static_cast<std::uint8_t>(papers[i].valid);
            }
            unsigned masked_words{},filled_words{};std::size_t mask_bytes{},fill_bytes{};
            for(std::size_t r=0;r<mask_requests.size();++r) {
                const auto& request=mask_requests[r];
                const auto* record=p.host_ink_mask_output.get()+request.output;
                if(record[5]!=InkCover::grown && record[5]!=InkCover::two_class && record[5]!=InkCover::thinned)continue;
                auto& word=result.words[static_cast<size_t>(request.colors)];
                InkCover cover;cover.width=static_cast<std::uint16_t>(request.width);cover.height=static_cast<std::uint16_t>(request.height);
                cover.cell=static_cast<std::uint8_t>(request.cell);cover.kind=record[5];
                cover.paper_insets=record[7];
                cover.dx=static_cast<std::int16_t>(-request.innerX);cover.dy=static_cast<std::int16_t>(-request.innerY);
                cover.box_width=static_cast<std::uint16_t>(request.innerWidth);cover.box_height=static_cast<std::uint16_t>(request.innerHeight);
                const auto u16=[&](int at){return record[at]|(record[at+1]<<8);};
                if(u16(0)!=request.width || u16(2)!=request.height || record[4]!=request.cell || record[6]>1 ||
                   static_cast<std::int16_t>(u16(8))!=cover.dx || static_cast<std::int16_t>(u16(10))!=cover.dy ||
                   u16(12)!=request.innerWidth || u16(14)!=request.innerHeight)
                    throw std::runtime_error("Ink mask metadata is invalid.");
                const auto bit_bytes=static_cast<std::size_t>(cover.stride())*cover.height,grid_bytes=static_cast<std::size_t>(cover.columns())*cover.rows()*3;
                cover.bits.assign(record+InkCover::header_bytes,record+InkCover::header_bytes+bit_bytes);
                cover.grid.assign(record+InkCover::header_bytes+bit_bytes,record+InkCover::header_bytes+bit_bytes+grid_bytes);
                const auto masked=cover.masked_pixels();
                if(!masked)continue;
                // Flat paper (decision 0026) or a background grid without visible
                // steps travels as one colour.
                std::array<int,3> low{255,255,255},high{},sum{};
                for(size_t k=0;k<cover.grid.size();k+=3)for(int c=0;c<3;++c){low[c]=std::min<int>(low[c],cover.grid[k+c]);high[c]=std::max<int>(high[c],cover.grid[k+c]);sum[c]+=cover.grid[k+c];}
                const bool uniform=high[0]-low[0]<=4 && high[1]-low[1]<=4 && high[2]-low[2]<=4;
                const bool flat=word.paper_spread<=flat_paper_limit || uniform;
                if(flat) {
                    const auto cells=static_cast<int>(cover.grid.size()/3);
                    std::array<std::uint8_t,3> one{};
                    for(int c=0;c<3;++c)one[c]=static_cast<std::uint8_t>(word.paper_spread<=flat_paper_limit?word.colors.background[c]:(sum[c]+cells/2)/cells);
                    cover.cell=0;cover.grid.assign(one.begin(),one.end());
                }
                // Round 9: the per-pixel fill on paper that is not flat, planned on the
                // GPU in request order while the packed buffer lasts; a word past it
                // keeps the grid.
                const auto counted=static_cast<std::uint32_t>(record[16])|(static_cast<std::uint32_t>(record[17])<<8)|
                                   (static_cast<std::uint32_t>(record[18])<<16)|(static_cast<std::uint32_t>(record[19])<<24);
                const int offset=cover_fill_off?-1:p.host_ink_fill_offsets.get()[r];
                if(offset>=0 && record[6]==1 && !flat && counted==masked && static_cast<std::size_t>(offset)+3ULL*masked<=fill_copy) {
                    const auto* from=p.host_ink_fill_packed.get()+offset;
                    cover.fill.assign(from,from+3ULL*masked);
                    fill_bytes+=cover.fill.size();++filled_words;
                }
                cover.validate();mask_bytes+=cover.encoded_bytes();++masked_words;
                word.ink_cover=std::make_shared<const InkCover>(std::move(cover));
            }
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"paper_ring_profile\",\"words\":%zu,\"mask_requests\":%zu,\"masked_words\":%u,\"filled_words\":%u,\"mask_bytes\":%zu,\"fill_bytes\":%zu,\"fill_copy\":%zu,\"state_bytes\":%zu,\"wait_ms\":%.6f,\"ms\":%.6f}\n",
                result.words.size(),mask_requests.size(),masked_words,filled_words,mask_bytes,fill_bytes,fill_copy,mask_state,masks_ms,elapsed_ms(ring_started));
            // Private: one numeric row per mask request (box, kind, masked pixels); no text.
            if(diagnostic_trace && on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_MASK_ROWS"))
                for(const auto& request:mask_requests) {
                    const auto* record=p.host_ink_mask_output.get()+request.output;
                    const auto& cover=result.words[static_cast<size_t>(request.colors)].ink_cover;
                    std::fprintf(diagnostic_output(),"{\"event\":\"ink_mask_request\",\"box\":[%d,%d,%d,%d],\"rectangle\":[%d,%d,%d,%d],\"kind\":%u,\"masked\":%u,\"fill\":%s,\"spread\":%u}\n",
                        request.x+request.innerX,request.y+request.innerY,request.innerWidth,request.innerHeight,request.x,request.y,request.width,request.height,
                        static_cast<unsigned>(record[5]),cover?cover->masked_pixels():0U,cover && !cover->fill.empty()?"true":"false",
                        static_cast<unsigned>(result.words[static_cast<size_t>(request.colors)].paper_spread));
                }
        }
        if(refuse_palette_measurement || refuse_palette_fit)
            std::fprintf(stderr,"{\"event\":\"private_palette_refusal\",\"measurements\":%u,\"fits\":%u,\"recognized_text_saved\":false}\n",refused_measurements,refused_fits);
        {
            std::vector<Word> kept_words;kept_words.reserve(result.words.size());
            std::vector<gpu::OrientedFit> kept_fits;kept_fits.reserve(result.words.size());
            for(size_t i=0;i<result.words.size();++i)if(!overlaps_privacy(result.words[i],masks)){
                kept_words.push_back(std::move(result.words[i]));
                kept_fits.push_back(final_fits.empty()?p.host_fits.get()[i]:final_fits[i]);
            }
            result.words=std::move(kept_words);
            // Council round 8: an outlined word measured inside out takes its row's colours.
            const auto recoloured=vote_row_colours<Word>(result.words);
            result.row_colour_votes=static_cast<unsigned>(recoloured.size());
            propagate_line_outlines<Word>(result.words);
            std::vector<StrokeVote> kept_votes(result.words.size());
            for(size_t i=0;i<result.words.size();++i)
                if(result.words[i].ink_fitted && std::find(recoloured.begin(),recoloured.end(),i)==recoloured.end())
                    kept_votes[i]=measure_word_stroke_vote(result.words[i].text,kept_fits[i],result.words[i].colors);
            smooth_line_weights<Word>(result.words,kept_votes);
        }
    }
    mark(&PipelineTiming::ink_ms);
    std::stable_sort(result.words.begin(),result.words.end(),[&](const Word& a,const Word& b) {
        if(a.line!=b.line)return a.line<b.line;
        const auto& q=candidates[a.line].quad;const float ux=q.xy[2]-q.xy[0],uy=q.xy[3]-q.xy[1];
        const auto& ea=a.order_edge;const auto& eb=b.order_edge;
        return (ea[0]+ea[2])*ux+(ea[1]+ea[3])*uy < (eb[0]+eb[2])*ux+(eb[1]+eb[3])*uy;
    });
    mark(&PipelineTiming::post_ms);
}

} // namespace okuread::prototype
