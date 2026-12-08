#include "engine.hpp"
#include "isolated_desktop.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <cstdio>
#include <numeric>

using namespace okuread;
using namespace okuread::prototype;
namespace {
void require(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
Digest infer(Engine& engine,Stream& stream,const std::array<std::int64_t,4>& shape,unsigned upcoming=2,unsigned seed=0,bool scratch=false){
    const auto binding=engine.bind(shape,scratch);
    const auto elements=static_cast<size_t>(shape[0]*shape[1]*shape[2]*shape[3]);
    std::vector<float> input(elements);
    for(size_t i=0;i<elements;++i)input[i]=(static_cast<int>((i+seed)%257)-128)/128.F;
    check(cudaMemcpyAsync(binding.input,input.data(),input.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"contract_input");
    engine.enqueue(stream.get(),upcoming);
    const auto count=std::accumulate(binding.output_shape.begin(),binding.output_shape.end(),size_t{1},std::multiplies<>{});
    std::vector<float> output(count);
    check(cudaMemcpyAsync(output.data(),binding.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"contract_numeric_output");
    stream.wait();return sha256(std::as_bytes(std::span(output)));
}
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
        for(const auto& shape:{a,b}){
            const auto expected=infer(ordinary,ordinary_stream,shape);
            const auto peer_expected=infer(ordinary,ordinary_stream,shape,2,83);
            const auto first=replay.bind(shape),second=peer.bind(shape);
            if(shape==a){
                require(first.output==scratch.data() && second.output==first.output,"shared_output_same_address");
                require(replay.memory_bytes()==ordinary.memory_bytes() && peer.memory_bytes()==3*48*1024*sizeof(float),
                        "shared_output_charged_once");
            }else{
                require(first.output!=scratch.data() && second.output!=scratch.data() && first.output!=second.output,"larger_private_outputs");
            }
            for(unsigned i=0;i<3;++i){
                // The preceding detector stage may freely overwrite this storage.
                check(cudaMemsetAsync(scratch.data(),0xff,128*1024,replay_stream.get()),"contract_scratch_overwrite");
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
        std::printf("{\"event\":\"engine_graph_contract\",\"passed\":true,\"shape_changes\":2,\"failed_bind_rebound\":true,\"pre_inference_disable\":true,\"late_disable_rejected\":true,\"detector_spare_gate\":true,\"spare_on_page_switch_only\":true}\n");
        return 0;
    }catch(const std::exception& error){
        std::fprintf(stderr,"{\"event\":\"engine_graph_contract_failure\",\"reason\":\"%s\"}\n",error.what());return 1;
    }
}
