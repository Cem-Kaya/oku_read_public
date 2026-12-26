#include "engine.hpp"
#include "isolated_desktop.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <okuread/prototype/ocr_types.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <cstdio>
#include <numeric>
#include <string_view>

using namespace okuread;
using namespace okuread::prototype;
namespace {
void require(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
size_t output_elements(const TensorBinding& binding) {
    return std::accumulate(binding.output_shape.begin(),binding.output_shape.end(),size_t{1},
                           [](size_t total,std::int64_t size){return total*static_cast<size_t>(size);});
}
Digest infer(Engine& engine,Stream& stream,const std::array<std::int64_t,4>& shape,unsigned upcoming=2,unsigned seed=0,bool scratch=false){
    const auto binding=engine.bind(shape,scratch);
    const auto elements=static_cast<size_t>(shape[0]*shape[1]*shape[2]*shape[3]);
    std::vector<float> input(elements);
    for(size_t i=0;i<elements;++i)input[i]=(static_cast<int>((i+seed)%257)-128)/128.F;
    check(cudaMemcpyAsync(binding.input,input.data(),input.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"contract_input");
    engine.enqueue(stream.get(),upcoming);
    std::vector<float> output(output_elements(binding));
    check(cudaMemcpyAsync(output.data(),binding.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"contract_numeric_output");
    stream.wait();return sha256(std::as_bytes(std::span(output)));
}
#ifndef OKUREAD_TENSORRT_RTX
using Shape=std::array<std::int64_t,4>;
Shape recognizer_rows(int count) { return {count,3,48,1024}; }
// The engines of a page as the pipeline loads them: one stream, one activation
// workspace, and the largest batch of each model bound first.
struct PageEngines {
    Stream stream;EngineWorkspace workspace{stream.get()};EngineOutputScratch scratch{stream.get(),1024*1024};
    Engine detector,medium,proposer,small;
    PageEngines(const std::filesystem::path& data,bool replay):
        detector(load(data,true,false,false)),medium(load(data,false,false,false)),proposer(load(data,true,true,false)),small(load(data,false,false,true)) {
        if(!replay)for(auto* engine:{&detector,&medium,&proposer,&small})engine->disable_replay_before_inference();
        (void)detector.bind(Shape{1,3,960,960},true);
        (void)proposer.bind(Shape{proposer.tiles_per_call(960,960),3,960,960},true);
        for(auto* engine:{&medium,&small})(void)engine->bind(recognizer_rows(engine->rows_per_call()));
    }
private:
    Engine load(const std::filesystem::path& data,bool detection,bool tiny,bool small_tier) {
        return Engine(data,detection,0,stream.get(),false,[] {return false;},[](const std::string&){},EnginePrecision::preferred,nullptr,false,{},
                      tiny,small_tier,&workspace,detection?nullptr:&scratch);
    }
};
// One generated image per item, so that a mixed-up item changes the output.
std::vector<float> generated(const Shape& shape,std::span<const unsigned> seeds) {
    const auto item=static_cast<size_t>(shape[1]*shape[2]*shape[3]);
    std::vector<float> input(item*seeds.size());
    for(size_t i=0;i<input.size();++i)input[i]=(static_cast<int>((i%item+seeds[i/item])%257)-128)/128.F;
    return input;
}
std::vector<Digest> infer_items(Engine& engine,Stream& stream,const Shape& shape,std::span<const unsigned> seeds) {
    const auto binding=engine.bind(shape);const auto input=generated(shape,seeds);
    check(cudaMemcpyAsync(binding.input,input.data(),input.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"contract_batch_input");
    engine.enqueue(stream.get(),2);
    std::vector<float> output(output_elements(binding));
    check(cudaMemcpyAsync(output.data(),binding.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"contract_batch_output");
    stream.wait();
    const auto item=output.size()/seeds.size();std::vector<Digest> result;
    for(size_t i=0;i<seeds.size();++i)result.push_back(sha256(std::as_bytes(std::span(output).subspan(i*item,item))));
    return result;
}
// A tile or row reads alike in every slot of a batch and beside every neighbour.
void batch_items_are_independent(Engine& engine,Stream& stream,const Shape& shape) {
    std::vector<unsigned> seeds(static_cast<size_t>(shape[0]));std::iota(seeds.begin(),seeds.end(),1U);
    require(seeds.size()>1,"items_share_a_call");
    const auto first=infer_items(engine,stream,shape,seeds);
    auto rotated=seeds;std::rotate(rotated.begin(),rotated.begin()+1,rotated.end());
    const auto moved=infer_items(engine,stream,shape,rotated);
    auto mixed=seeds;for(size_t i=1;i<mixed.size();i+=2)mixed[i]+=100;
    const auto beside=infer_items(engine,stream,shape,mixed);
    for(size_t i=0;i<seeds.size();++i) {
        const auto next=(i+1)%seeds.size();
        require(first[i]!=first[next],"batch_items_have_their_own_output");
        if(moved[i]!=first[next])std::fprintf(stderr,"Batch %lld x %lld x %lld, slot %zu\n",shape[0],shape[2],shape[3],i);
        require(moved[i]==first[next],"batch_item_independent_of_slot");
        require((beside[i]==first[i])==(i%2==0),"batch_item_independent_of_neighbours");
    }
}
// One context per request, and only after enough calls had to use a larger batch.
void keep_batch_sizes(Engine& engine,unsigned shapes) {
    const auto missing=[&](unsigned count) {return !engine.keeps_shapes(count);};
    unsigned kept=1;while(!missing(kept+1))++kept;
    require(kept<shapes,"batch_sizes_kept_only_on_request");
    for(unsigned call=1;call<Engine::patience;++call)engine.want_shapes(shapes);
    require(!engine.create_requested_contexts(),"a_few_larger_batches_cost_less_than_a_context");
    engine.want_shapes(shapes);
    for(;kept<shapes;++kept) {
        require(engine.create_requested_contexts(),"requested_context_created");
        engine.adopt_requested_contexts();
        require(!missing(kept+1) && missing(kept+2),"one_context_per_request");
    }
    engine.want_shapes(shapes);
    require(!engine.create_requested_contexts(true),"no_context_beyond_the_request");
}
// Once asked, a recognizer keeps a captured graph for each batch size in use.
// The input stays at one address, so a caller may fill it before it knows the size.
void batch_sizes_replay(Engine& engine,Stream& stream,Engine& plain,Stream& plain_stream,const std::array<int,3>& sizes) {
    const auto* input=engine.bind(recognizer_rows(engine.rows_per_call())).input;
    std::vector<Digest> expected;
    for(const int rows:sizes)expected.push_back(infer(plain,plain_stream,recognizer_rows(rows)));
    keep_batch_sizes(engine,static_cast<unsigned>(sizes.size()));
    require(plain.keeps_shapes(8),"without_graphs_any_batch_size_is_ready");
    const auto round=[&] {
        for(size_t i=0;i<sizes.size();++i) {
            require(engine.bind(recognizer_rows(sizes[i])).input==input,"one_input_address_for_every_batch_size");
            require(infer(engine,stream,recognizer_rows(sizes[i]))==expected[i],"batch_size_exact");
        }
    };
    round();round();
    const auto ready=engine.replay_stats();
    for(unsigned i=0;i<3;++i)round();
    const auto alternated=engine.replay_stats();
    require(alternated.captures==ready.captures && alternated.releases==ready.releases && alternated.plain==ready.plain &&
            alternated.replays==ready.replays+3*sizes.size(),"alternating_batch_sizes_replay_parked_graphs");
}
// Two page tile shapes ask for one context at once. A single tile of both
// levels needs two more, which arrive like the smaller batches above.
void level_shapes_replay(Engine& engine,Stream& stream) {
    const std::array<Shape,4> shapes{Shape{engine.tiles_per_call(960,960),3,960,960},Shape{engine.tiles_per_call(576,672),3,576,672},
                                     Shape{1,3,960,960},Shape{1,3,576,672}};
    const auto levels=[&](size_t count) {
        std::vector<Digest> result;
        for(size_t i=0;i<count;++i)result.push_back(infer(engine,stream,shapes[i]));
        return result;
    };
    const auto expected=levels(2);(void)levels(2);
    require(engine.create_requested_contexts(),"second_level_asks_at_once");
    engine.adopt_requested_contexts();
    require(engine.keeps_shapes(2) && !engine.keeps_shapes(3) && !engine.create_requested_contexts(true),"one_context_for_the_second_level");
    keep_batch_sizes(engine,4);
    const auto all=levels(4);
    require(all[0]==expected[0] && all[1]==expected[1],"level_exact");
    for(unsigned i=0;i<2;++i)require(levels(4)==all,"level_exact");
    const auto ready=engine.replay_stats();
    for(unsigned i=0;i<3;++i)require(levels(4)==all,"level_exact");
    const auto alternated=engine.replay_stats();
    require(alternated.captures==ready.captures && alternated.releases==ready.releases && alternated.plain==ready.plain &&
            alternated.replays==ready.replays+3*shapes.size(),"alternating_levels_replay_parked_graphs");
}
// Engines that share the activation workspace follow each other on the stream.
// The host does not wait where the workspace changes its owner, and every
// output still equals that of a call which had the GPU to itself.
std::vector<Digest> shared_workspace_order(PageEngines& page) {
    struct Step {Engine& engine;Shape shape;};
    const std::vector<Step> steps{
        {page.detector,{1,3,960,960}},{page.proposer,{page.proposer.tiles_per_call(576,672),3,576,672}},
        {page.small,recognizer_rows(page.small.rows_per_call())},{page.medium,recognizer_rows(gpu::half_batch)}};
    std::vector<DeviceBuffer<float>> inputs(steps.size()),outputs(steps.size());std::vector<size_t> elements(steps.size());
    for(size_t i=0;i<steps.size();++i) {
        std::vector<unsigned> seeds(static_cast<size_t>(steps[i].shape[0]));std::iota(seeds.begin(),seeds.end(),static_cast<unsigned>(17*i));
        const auto input=generated(steps[i].shape,seeds);
        check(cudaMemcpyAsync(inputs[i].reserve(input.size()),input.data(),input.size()*sizeof(float),cudaMemcpyHostToDevice,page.stream.get()),"contract_order_input");
        page.stream.wait();
    }
    const auto submit=[&](size_t i) {
        const auto binding=steps[i].engine.bind(steps[i].shape);elements[i]=output_elements(binding);
        check(cudaMemcpyAsync(binding.input,inputs[i].get(),inputs[i].bytes(),cudaMemcpyDeviceToDevice,page.stream.get()),"contract_order_fill");
        steps[i].engine.enqueue(page.stream.get(),2);
        check(cudaMemcpyAsync(outputs[i].reserve(elements[i]),binding.output,elements[i]*sizeof(float),cudaMemcpyDeviceToDevice,page.stream.get()),"contract_order_keep");
    };
    const auto digests=[&] {
        std::vector<Digest> result;
        for(size_t i=0;i<steps.size();++i) {
            std::vector<float> output(elements[i]);
            check(cudaMemcpyAsync(output.data(),outputs[i].get(),output.size()*sizeof(float),cudaMemcpyDeviceToHost,page.stream.get()),"contract_order_output");
            page.stream.wait();result.push_back(sha256(std::as_bytes(std::span(output))));
        }
        return result;
    };
    // The second pass captures the graphs, so the passes below bind and wait for nothing.
    for(unsigned pass=0;pass<2;++pass)for(size_t i=0;i<steps.size();++i){submit(i);page.stream.wait();}
    const auto alone=digests();
    for(unsigned pass=0;pass<4;++pass) {
        for(auto& output:outputs)check(cudaMemsetAsync(output.get(),0xff,output.bytes(),page.stream.get()),"contract_order_overwrite");
        for(unsigned repeat=0;repeat<4;++repeat)for(size_t i=0;i<steps.size();++i)submit(i);
        require(digests()==alone,"shared_workspace_output_exact");
    }
    return alone;
}
void page_engines_contract(const std::filesystem::path& data) {
    PageEngines plain(data,false),page(data,true);
    require(page.small.rows_per_call()==gpu::small_batch && page.medium.rows_per_call()==gpu::recognition_batch,"recognizer_rows_per_call");
    for(auto* engine:{&page.medium,&page.small})
        require(engine->bind(recognizer_rows(engine->rows_per_call())).compact_scores(),"class_scores_replace_the_full_output");
    for(const auto& [height,width]:{std::pair{960,960},std::pair{576,672}})
        batch_items_are_independent(page.proposer,page.stream,{page.proposer.tiles_per_call(height,width),3,height,width});
    for(auto* engine:{&page.medium,&page.small})
        batch_items_are_independent(*engine,page.stream,recognizer_rows(engine->rows_per_call()));
    batch_sizes_replay(page.small,page.stream,plain.small,plain.stream,{gpu::small_batch,gpu::recognition_batch,gpu::short_batch});
    batch_sizes_replay(page.medium,page.stream,plain.medium,plain.stream,{gpu::recognition_batch,gpu::half_batch,gpu::short_batch});
    level_shapes_replay(page.proposer,page.stream);
    require(shared_workspace_order(page)==shared_workspace_order(plain),"replayed_graphs_equal_plain_inference");
    require(plain.detector.replay_stats().replays==0 && page.detector.replay_stats().replays>0,"both_inference_paths_ran");
}
// Layers that run OkuRead's own kernels. TensorRT adds copies in front of some.
int own_layers(const Engine& engine) {
    const auto text=engine.test_layer_information();int count=0;
    for(size_t at=text.find('"');at!=std::string::npos;) {
        const auto end=text.find('"',at+1);if(end==std::string::npos)break;
        const auto name=std::string_view(text).substr(at+1,end-at-1);
        if(name.find("PluginV3")!=std::string_view::npos && !name.starts_with("Reformatting"))++count;
        at=text.find('"',end+1);
    }
    return count;
}
void own_operations_are_in_use(const std::filesystem::path& data) {
    PageEngines page(data,true);
    // The first layers, every unit of the backbone, and all layers behind it.
    require(own_layers(page.detector)==1+13+1 && own_layers(page.proposer)==1+13+1,"own_operations_in_detectors");
    // Behind the backbone of a recognizer are its text encoder and its class head.
    require(own_layers(page.medium)==1+14+2 && own_layers(page.small)==1+13+2,"own_operations_in_recognizers");
}
#endif
}
int main(){
    if(!on_isolated_test_desktop())return 77;
    try{
        select_device(0);
        const std::filesystem::path data=okuread::installation::data_root();
        const auto cancel=[] {return false;};const auto progress=[](const std::string&){};
        Stream ordinary_stream,replay_stream;
        SetEnvironmentVariableW(L"OKUREAD_TEST_GRAPH_DISABLED",L"1");
        Engine ordinary(data,false,0,ordinary_stream.get(),false,cancel,progress);
        SetEnvironmentVariableW(L"OKUREAD_TEST_GRAPH_DISABLED",nullptr);
        EngineWorkspace workspace(replay_stream.get());
        EngineOutputScratch scratch(replay_stream.get(),0);
        Engine replay(data,false,0,replay_stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,false,{},false,false,&workspace,&scratch);
        Engine peer(data,false,0,replay_stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,false,{},false,false,&workspace,&scratch);
        require(replay.memory_bytes()==ordinary.memory_bytes() && replay.memory_bytes()>0 && peer.memory_bytes()==0,
                "shared_activation_charged_once");
        require(replay.bf16() && replay.replay_reservation_bytes()==64ULL*1024*1024,"reservation_admission");
        require(replay.replay_stats().plain==0 && replay.replay_stats().captures==0,"no_preload_inference");
        const std::array<std::int64_t,4> a{1,3,48,1024},b{8,3,48,1024};
        size_t shared_bytes{};
        for(const auto& shape:{a,b}){
            const auto expected=infer(ordinary,ordinary_stream,shape);
            const auto peer_expected=infer(ordinary,ordinary_stream,shape,2,83);
            const auto first=replay.bind(shape),second=peer.bind(shape);
            if(shape==a){
                require(first.output==scratch.data() && second.output==first.output,"shared_output_same_address");
                shared_bytes=output_elements(first)*sizeof(float);
                require(replay.memory_bytes()==ordinary.memory_bytes() && peer.memory_bytes()==3*48*1024*sizeof(float),
                        "shared_output_charged_once");
            }else{
                require(first.output!=scratch.data() && second.output!=scratch.data() && first.output!=second.output,"larger_private_outputs");
            }
            for(unsigned i=0;i<3;++i){
                // The preceding detector stage may freely overwrite this storage.
                check(cudaMemsetAsync(scratch.data(),0xff,shared_bytes,replay_stream.get()),"contract_scratch_overwrite");
                require(infer(replay,replay_stream,shape)==expected,"graph_output_exact");
                require(infer(peer,replay_stream,shape,2,83)==peer_expected,"shared_graph_output_exact");
            }
            if(shape==a){
                (void)replay.bind(b);
                require(infer(peer,replay_stream,a,2,83)==peer_expected,"peer_graph_survives_private_growth");
            }
        }
        require(replay.replay_stats().captures==2 && replay.replay_stats().releases==1,"one_graph_per_shape");
        const auto before=replay.replay_stats().binds;
        replay.test_fail_next_bind();bool bind_failed{};
        try{(void)replay.bind(a);}catch(const std::runtime_error&){bind_failed=true;}
        require(bind_failed,"bind_fault_not_exercised");
        bool rejected{};try{replay.enqueue(replay_stream.get());}catch(const std::logic_error&){rejected=true;}
        require(rejected,"binding_failure_authority");
        const auto expected=infer(ordinary,ordinary_stream,b);
        require(infer(replay,replay_stream,b)==expected && replay.replay_stats().binds==before+2,"old_shape_retry_rebound");
        Stream budget_stream;Engine budget(data,false,0,budget_stream.get(),false,cancel,progress);
        require(budget.replay_reservation_bytes()==64ULL*1024*1024,"initial_reservation");
        budget.disable_replay_before_inference();require(budget.replay_reservation_bytes()==0,"reservation_disabled");
        require(infer(budget,budget_stream,a)==infer(ordinary,ordinary_stream,a),"disabled_graph_exact");
        bool late_rejected{};try{budget.disable_replay_before_inference();}catch(const std::logic_error&){late_rejected=true;}
        require(late_rejected,"late_reservation_release");
        // Detector spare contexts. A spare requested by a change between two page shapes is created
        // off this thread; the very next bind (as the request-wake scratch load
        // does, with no analysis in between) must wait for it and park the old
        // shape's graph in it. Alternating shapes then replay both graphs.
        {
            Stream plain_stream,spare_stream;
            SetEnvironmentVariableW(L"OKUREAD_TEST_GRAPH_DISABLED",L"1");
            Engine plain(data,true,0,plain_stream.get(),false,cancel,progress);
            SetEnvironmentVariableW(L"OKUREAD_TEST_GRAPH_DISABLED",nullptr);
            EngineWorkspace detector_workspace(spare_stream.get());
            Engine detector(data,true,0,spare_stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,false,{},false,false,&detector_workspace);
            const std::array<std::int64_t,4> small{1,3,480,960},large{1,3,960,960};
            const auto small_expected=infer(plain,plain_stream,small),large_expected=infer(plain,plain_stream,large);
            for(unsigned i=0;i<2;++i)require(infer(detector,spare_stream,small)==small_expected,"detector_small_exact");
            for(unsigned i=0;i<2;++i)require(infer(detector,spare_stream,large)==large_expected,"detector_large_exact");
            const auto requested=detector.replay_stats();
            require(requested.captures==2 && requested.releases==1,"detector_shape_change_without_spare");
            detector.create_requested_contexts();
            require(infer(detector,spare_stream,small)==small_expected,"detector_bind_during_creation_exact");
            require(infer(detector,spare_stream,small)==small_expected,"detector_small_in_new_context_exact");
            const auto adopted=detector.replay_stats();
            require(adopted.releases==requested.releases,"spare_adopted_before_first_bind");
            for(unsigned round=0;round<3;++round){
                require(infer(detector,spare_stream,large)==large_expected,"parked_large_graph_exact");
                require(infer(detector,spare_stream,small)==small_expected,"parked_small_graph_exact");
            }
            const auto alternated=detector.replay_stats();
            require(alternated.captures==adopted.captures && alternated.releases==adopted.releases && alternated.replays>=adopted.replays+6,
                    "alternating_shapes_replay_parked_graphs");
            detector.create_requested_contexts(); // At the spare limit: nothing is created.
            require(infer(detector,spare_stream,large)==large_expected && detector.replay_stats().releases==alternated.releases,"spare_limit_kept");
        }
        // A page with one tile shape between preload and request-wake scratch
        // binds never asks for a spare: scratch binds are not page shapes.
        {
            Stream wake_stream;EngineWorkspace wake_workspace(wake_stream.get());
            Engine detector(data,true,0,wake_stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,false,{},false,false,&wake_workspace);
            const std::array<std::int64_t,4> page{1,3,480,960},wake{1,3,960,960};
            (void)detector.bind(wake,true);
            for(unsigned read=0;read<3;++read){
                (void)infer(detector,wake_stream,wake,0,0,true);
                for(unsigned i=0;i<2;++i)(void)infer(detector,wake_stream,page);
                detector.create_requested_contexts();
            }
            const auto settled=detector.replay_stats();
            (void)infer(detector,wake_stream,wake,0,0,true);
            require(detector.replay_stats().releases==settled.releases+1,"scratch_bind_asks_for_no_spare");
        }
#ifndef OKUREAD_TENSORRT_RTX
        own_operations_are_in_use(data);
        page_engines_contract(data);
#endif
        std::printf("{\"event\":\"engine_graph_contract\",\"passed\":true,\"shape_changes\":2,\"failed_bind_rebound\":true,\"pre_inference_disable\":true,\"late_disable_rejected\":true,\"detector_spare_gate\":true,\"spare_on_page_switch_only\":true}\n");
        return 0;
    }catch(const std::exception& error){
        std::fprintf(stderr,"{\"event\":\"engine_graph_contract_failure\",\"reason\":\"%s\"}\n",error.what());return 1;
    }
}
