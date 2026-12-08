#include "model_residency.hpp"
#include "protocol.hpp"
#include <cstdio>

using namespace std::chrono_literals;
using okuread::prototype::ModelResidency;
int main(){
    unsigned checks{},failures{};
    const auto check=[&](bool value,const char* name){++checks;if(!value){++failures;std::fprintf(stderr,"FAIL %s\n",name);}};
    using E=ModelResidency::Eviction;
    using P=ModelResidency::Place;
    const auto zero=ModelResidency::Time{}+1h;
    ModelResidency state;
    check(state.due(zero+24h)==E::none,"idle app does not create model work");
    state.begin();
    check(state.due(zero+24h)==E::none,"active work never evicted");
    state.completed(zero);
    check(state.place()==P::gpu && state.due(zero+59999ms)==E::none,"GPU stays through configured interval");
    check(state.due(zero+60s)==E::gpu,"GPU expires exactly at sixty seconds");
    check(state.due(zero+60s)==E::gpu,"action remains due until applied");
    state.released_gpu();
    check(state.place()==P::system_memory && state.due(zero+899999ms)==E::none,"host bytes survive GPU eviction");
    check(state.due(zero+900s)==E::all,"host bytes expire from same activity clock");
    state.released_all();
    check(state.due(zero+1h)==E::none,"unloaded state does not repeat release or preload");
    state.completed(zero);state.automatic(true);
    check(state.due(zero+24h)==E::none,"auto refresh keeps models ready");
    state.automatic(false);
    check(state.due(zero+901s)==E::all,"stopping auto does not reset idle clock");
    state.begin();
    check(state.due(zero+901s)==E::none,"request wins over elapsed idle timer");
    state.completed(zero+902s);
    check(state.due(zero+950s)==E::none && state.due(zero+962s)==E::gpu,"completed request restarts retention");
    state.released_gpu();state.begin();state.completed(zero+980s);
    check(state.place()==P::gpu && state.due(zero+1039s)==E::none,"reload transitions from RAM to GPU");
    state.begin();state.failed();
    check(state.due(zero+1040s)==E::gpu,"failed request does not invent successful model use");
    state.configure({0ms,0ms});
    check(state.due(zero+980s)==E::all,"zero retention releases after safe completion");
    check(state.due(zero+979s)==E::none,"backward timestamp cannot underflow");
    state.configure({30s,2min});
    check(state.due(zero+1010s)==E::gpu,"configuration uses existing idle clock");
    for(const auto bad:{okuread::prototype::ModelRetention{-1ms,1s},{2s,1s},{1s,25h},{25h,25h}}){
        bool refused{};try{state.configure(bad);}catch(const std::invalid_argument&){refused=true;}
        check(refused && state.retention()==okuread::prototype::ModelRetention{30s,2min},"invalid settings are rejected atomically");
    }
    // A generated timeline sweeps both deadlines and reload transitions without
    // depending on wall time, GPU scheduling, or implementation polling rate.
    for(unsigned completed=0;completed<10;++completed){
        const auto activity=zero+std::chrono::seconds(completed*1000);state.completed(activity);
        for(unsigned idle=0;idle<150;++idle){
            const auto expected=idle<30?E::none:idle<120?E::gpu:E::all;
            check(state.due(activity+std::chrono::seconds(idle))==expected,"independent idle timeline");
        }
    }
    using namespace okuread::prototype;
    for(const auto budget:{512U,1536U,8192U})for(const bool gpu:{false,true})for(const bool memory:{false,true})for(const bool extra:{false,true}){
        const ipc::ResidencyOptions original{budget,gpu,memory,extra};
        const auto decoded=ipc::ResidencyOptions::decode(original.encode());
        check(decoded.budget_mib==budget && decoded.gpu==gpu && decoded.memory==memory && decoded.extra_models==extra,"residency wire preserves independent GPU and RAM flags");
    }
    for(const auto bad:{0U,511U<<8,8193U<<8,(1536U<<8)|8U,(1536U<<8)|128U}){
        bool refused{};try{(void)ipc::ResidencyOptions::decode(bad);}catch(const std::invalid_argument&){refused=true;}
        check(refused,"residency wire rejects unknown flags and invalid budgets");
    }
    const ipc::ResidencyState expected{137000000,0,true};
    const auto wire=expected.encode_for({0,7});ipc::Reader reader{wire.bytes};
    check(reader.token()==okuread::RequestToken{0,7},"model-control reply has separate authority");
    const auto decoded=ipc::ResidencyState::decode(reader);
    check(decoded.memory_bytes==expected.memory_bytes && !decoded.gpu_devices && decoded.memory_enabled,"model-control reply is numeric and complete");
    auto corrupt=wire.bytes;corrupt.push_back(std::byte{});ipc::Reader extra{corrupt};(void)extra.token();
    bool refused{};try{(void)ipc::ResidencyState::decode(extra);}catch(const std::runtime_error&){refused=true;}
    check(refused,"model-control reply rejects trailing bytes");
    std::printf("{\"checks\":%u,\"failures\":%u,\"gpu_used\":false,\"windows_created\":false}\n",checks,failures);
    return failures?1:0;
}
