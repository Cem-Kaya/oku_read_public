#include <okuread/app/session.hpp>
#include <okuread/display/geometry.hpp>
#include <okuread/capture/lease_state.hpp>
#include <okuread/scene/scene.hpp>
#include <okuread/analysis/scheduler.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <okuread/trace/ring.hpp>
#include <okuread/analysis/color.hpp>
#include <okuread/attention/hints.hpp>
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace okuread;
#define CHECK(...) do { if (!(__VA_ARGS__)) throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #__VA_ARGS__); } while(false)
template<class F> void throws(F&& f) { bool did = false; try { f(); } catch (const std::exception&) { did = true; } CHECK(did); }
std::span<const std::byte> bytes(const std::string& value) { return std::as_bytes(std::span(value.data(),value.size())); }

void geometry() {
    for (int length = 1; length <= 30720; ++length) {
        const auto axis = tile_axis(length);
        CHECK(!axis.empty()); CHECK(axis.front().origin == 0);
        int end = 0;
        for (const auto& tile : axis) {
            CHECK(tile.padded >= 32 && tile.padded <= 960 && tile.padded % 32 == 0);
            CHECK(tile.origin >= 0 && tile.origin <= end && tile.valid > 0 && tile.valid <= tile.padded);
            CHECK(tile.origin + tile.valid <= length);
            end = tile.origin + tile.valid;
        }
        CHECK(end == length);
        if (axis.size() == 1) CHECK(axis.front().origin == 0);
    }
    for (const Size size : {Size{1,1},{33,17},{1024,768},{1920,1080},{1080,1920},{7680,2160},{2160,7680},{15360,2160}})
        for (unsigned scale : {1U,2U}) {
            const auto tiles = tile_screen(size,scale);
            CHECK(tiles.size() == tile_axis(size.width * static_cast<int>(scale)).size() * tile_axis(size.height * static_cast<int>(scale)).size());
            CHECK(tiles.back().valid.x + tiles.back().valid.width == size.width * static_cast<int>(scale));
            CHECK(tiles.back().valid.y + tiles.back().valid.height == size.height * static_cast<int>(scale));
        }
    CHECK(tile_screen({1920,1080}).size() == 6);
    CHECK(tile_screen({7680,2160}).size() == 27);
    throws([] { (void)tile_axis(0); }); throws([] { (void)tile_screen({1,1},3); });
    for (auto rotation : {Rotation::identity,Rotation::clockwise90,Rotation::clockwise180,Rotation::clockwise270}) {
        const Size source{7,3}; const auto upright = upright_size(source,rotation);
        std::vector<bool> visited(21);
        for (int y=0; y<upright.height; ++y) for (int x=0; x<upright.width; ++x) {
            const auto p=source_point({x,y},source,rotation);
            CHECK(Rect{0,0,7,3}.contains(p));
            const auto index=static_cast<size_t>(p.y * 7 + p.x); CHECK(!visited[index]); visited[index]=true;
        }
    }
    CHECK(clamp_panel({2000,2000,1000,900},{-1080,-100,1080,1920}) == Rect{-1000,920,1000,900});
    CHECK(clamp_panel({0,0,4000,4000},{-1080,0,1080,1920}) == Rect{-1080,0,1080,1920});
    Display a; a.adapter=1; a.source=1; a.target=1; a.desktop={0,0,1920,1080};
    auto b=a; b.target=2; auto c=a; c.source=2; c.desktop.x=-1920;
    CHECK(deduplicate_clones({a,b,c}).size()==2);
}
void lifecycle() {
    Session s;
    CHECK(s.state()==AppState::tray_ready && !s.recurring_work_allowed());
    const auto first=s.refresh(); CHECK(first.show && first.start && !s.continuous());
    const auto old=*first.start;
    CHECK(!s.refresh().start); CHECK(!s.refresh().start); CHECK(s.pending());
    CHECK(!s.accepts(old));
    auto next=s.completed(old,true); CHECK(next.start && !next.publish_snapshot);
    auto ready=s.completed(*next.start,true); CHECK(ready.publish_snapshot && ready.close_capture);
    CHECK(s.state()==AppState::snapshot_visible && !s.recurring_work_allowed());
    for(int i=0;i<1000;++i) CHECK(!s.source_changed().start);
    auto live=s.set_continuous(true); CHECK(live.start && s.continuous());
    CHECK(!s.refresh().start && s.continuous());
    next=s.completed(*live.start,true); CHECK(next.start && s.continuous());
    (void)s.completed(*next.start,true); CHECK(s.recurring_work_allowed());
    auto changing=s.source_changed(); CHECK(changing.start);
    CHECK(!s.source_changed().start && s.accepts(*changing.start));
    auto changed=s.completed(*changing.start,true); CHECK(changed.publish_snapshot && changed.start);
    (void)s.completed(*changed.start,true);
    auto off=s.set_continuous(false); CHECK(off.close_capture && s.state()==AppState::snapshot_visible);
    const auto active=s.refresh(); CHECK(active.start);
    auto closed=s.close(); CHECK(closed.hide && closed.cancel && !s.accepts(*active.start));
    auto reopen=s.refresh(); CHECK(reopen.show && !reopen.start && !s.continuous());
    auto resumed=s.completed(*active.start,true); CHECK(resumed.start && !resumed.publish_snapshot);
    (void)s.completed(*resumed.start,true,false); CHECK(s.state()==AppState::unavailable);
    CHECK(!s.source_changed().start);
    const auto retry=s.refresh(); CHECK(retry.start);
    (void)s.quit(); CHECK(!s.accepts(*retry.start)); CHECK(!s.completed(*retry.start,true).start);
    CHECK(s.state()==AppState::quitting);
    // Close can retire a start effect before a worker exists. A newer Refresh
    // can still wait for that unsent effect to retire before it may start.
    Session queued;const auto unsent=queued.refresh();CHECK(unsent.start);
    CHECK(queued.request_token()==*unsent.start);
    CHECK(!queued.refresh().start);const auto waiting=queued.request_token();
    CHECK(queued.accepts(waiting) && !queued.accepts(*unsent.start));
    (void)queued.close();CHECK(!queued.accepts(waiting));
    CHECK(!queued.refresh().start);const auto reopened=queued.request_token();
    const auto retired=queued.completed(*unsent.start,false,false);
    CHECK(retired.start && *retired.start==reopened && queued.accepts(reopened));
    (void)queued.completed(*retired.start,true);CHECK(queued.has_snapshot());
}
void residency() {
    Session s;
    CHECK(!s.prepare(true,false).prepare_models);
    (void)s.residency_budget(true);
    CHECK(!s.prepare(false,true).prepare_models);
    CHECK(s.prepare(true,true).prepare_models);
    CHECK(!s.prepare(true,true).prepare_models);
    (void)s.prepared(true); CHECK(s.model_state()==ModelState::resident);
    auto first=s.refresh(); CHECK(first.start);
    CHECK(!s.set_keep_models_ready(false).unload_models);
    (void)s.close(); auto drained=s.completed(*first.start,true);
    CHECK(drained.unload_models && s.model_state()==ModelState::unloaded);
    CHECK(s.prepare(true,false).prepare_models);
    CHECK(s.prepared(true).unload_models);
    CHECK(!s.recurring_work_allowed());
    (void)s.set_keep_models_ready(true); CHECK(s.prepare(true,false).prepare_models);
    (void)s.memory_pressure(); CHECK(s.prepared(true).unload_models);
}
void leases() {
    LeaseState lease; throws([&]{lease.return_frame();});
    lease.mapped(); lease.reader(10); lease.reader(2); lease.close_readers();
    throws([&]{lease.reader(3);}); lease.joining(); lease.completed(2);
    throws([&]{lease.unmap_completed();}); lease.completed(10); lease.unmap_completed(); lease.return_frame();
    CHECK(lease.phase()==LeasePhase::returned); throws([&]{lease.return_frame();});
    LeaseState uncertain; uncertain.mapped(); uncertain.reader(7); uncertain.close_readers(); uncertain.joining(); uncertain.quarantine();
    throws([&]{uncertain.return_frame();}); throws([&]{uncertain.completed(7);});
}
LineResult result(std::uint64_t source=1) {
    LineResult r; r.monitor=1;r.id=1;r.source=source;r.verified_through=source;
    r.authority={1,1,1,1,1};r.bounds={10,20,100,30};r.text=u"Fixture text";r.language="en";r.confidence=0.95;r.strong_source=true;
    return r;
}
void scene_authority() {
    Scene s; s.open(1,1,1,{{1,1,{0,0,1920,1080}}},true,true); s.set_job(1,1);
    CHECK(s.observe(1,1,1,10,{},true)); auto r=result();
    const auto handle=s.admit(r); CHECK(handle && s.resolve(*handle));
    CHECK(!s.observe(1,1,1,100,{},true));
    CHECK(s.observe(1,1,2,20,{{10,20,100,30}},true));
    CHECK(!s.resolve(*handle) && !s.admit(r));
    r.verified_through=2; const auto renewed=s.admit(r); CHECK(renewed && *renewed!=*handle);
    CHECK(s.admit(r)==renewed);
    CHECK(!s.quiet_proof(1,1,3,40,false));
    CHECK(s.quiet_proof(1,1,3,40,true)); CHECK(s.resolve(*renewed));
    s.expire(141,100); CHECK(!s.resolve(*renewed) && !s.admit(r));
    CHECK(!s.quiet_proof(1,1,3,150,true));
    CHECK(s.observe(1,1,4,150,{},true)); r.source=4; r.verified_through=4;
    const auto restored=s.admit(r); CHECK(restored);
    s.policy(2,{{0,0,500,500}},false); CHECK(!s.resolve(*restored) && !s.admit(r));
    s.policy(3,{},false); r.authority.policy=3; CHECK(s.admit(r));
    s.set_job(1,2); CHECK(!s.admit(r));
    r.authority.job=2; r.high_risk=true; CHECK(!s.admit(r)); CHECK(s.admit(r,true));
    s.close(); CHECK(!s.resolve(*restored));
    throws([&]{s.open(1,3,1,{{1,1,{0,0,1920,1080}}},true);});
    s.open(2,3,1,{{1,2,{0,0,1920,1080}}},false,true); s.set_job(1,1);
    CHECK(s.observe(1,2,1,1,{},true)); r=result(); r.authority={2,2,3,1,1};
    const auto snapshot=s.admit(r); CHECK(snapshot);
    s.expire(99999999,1); CHECK(s.resolve(*snapshot));
    CHECK(s.observe(1,2,2,10,{{0,0,1920,1080}},false)); CHECK(s.resolve(*snapshot));
    s.policy(4,{},true); CHECK(!s.resolve(*snapshot));
}
void concurrent_revocation() {
    Scene s; s.open(1,1,1,{{1,1,{0,0,1920,1080}}},true,true); s.set_job(1,1);
    CHECK(s.observe(1,1,1,0,{},true)); const auto h=s.admit(result()); CHECK(h);
    std::atomic<bool> stop{}; std::atomic<unsigned> calls{};
    std::vector<std::thread> clients;
    for(unsigned i=0;i<4;++i) clients.emplace_back([&]{while(!stop.load()) { (void)s.resolve(*h); ++calls; }});
    while(calls.load()<1000) std::this_thread::yield();
    s.policy(2,{{0,0,1920,1080}},false);
    for(int i=0;i<1000;++i) CHECK(!s.resolve(*h));
    stop=true; for(auto& t:clients)t.join();
    CHECK(calls>=1000);
}
void privacy() {
    PrivacyQueryGate gate;
    gate.focus(1,Rect{0,0,100,100}); CHECK(!gate.suspended() && gate.masks().size()==1);
    const auto first=gate.begin(); CHECK(first && !gate.begin());
    gate.timeout(*first); CHECK(gate.outstanding() && !gate.begin());
    gate.focus(2,std::nullopt); CHECK(gate.suspended());
    CHECK(!gate.finish(*first,std::nullopt,true)); CHECK(!gate.outstanding() && gate.suspended());
    gate.focus(3,Rect{100,100,200,200}); const auto fresh=gate.begin(); CHECK(fresh);
    CHECK(gate.finish(*fresh,Rect{120,120,20,20},true)); CHECK(gate.masks().front()==Rect{120,120,20,20});
}
void scheduler() {
    Ledger ledger(10000);
    for(std::uint64_t m=1;m<=3;++m)for(std::uint64_t t=0;t<20;++t)ledger.add({m,t},0);
    std::uint64_t generation=2;
    for(Tick now=1;now<=200000;now+=1000) {
        ledger.changed({1,0},generation++,0,now);
        const auto next=ledger.next(now); CHECK(next); CHECK(!ledger.next(now));
        ledger.finish(*next,Coverage::accepted,true,now);
    }
    CHECK(ledger.due_count()==0);
    ledger.changed({2,1},2,2,201000); auto active=ledger.next(201001); CHECK(active);
    const auto due=ledger.get({2,1}).first_due;
    ledger.changed({2,1},3,1,202000);
    ledger.finish(*active,Coverage::accepted,true,203000); CHECK(ledger.due_count()==1 && ledger.get({2,1}).first_due==due);
    active=ledger.next(203001); CHECK(active); ledger.finish(*active,Coverage::capacity_unresolved,false,204000);
    CHECK(ledger.due_count()==1 && ledger.get({2,1}).first_due==due);
    active=ledger.next(204001); CHECK(active); ledger.cancel(*active); CHECK(ledger.due_count()==1);
    ChunkQueue queue; CHECK(queue.submit({1,2,100})); CHECK(!queue.submit({2,3,100}));
    CHECK(queue.submit({3,1,100})); CHECK(queue.start(10)->id==3); CHECK(!queue.start(10));
    CHECK(queue.submit({4,2,20})); queue.completed(3); CHECK(!queue.start(20));
}
void governor() {
    std::array<StageBudget,static_cast<size_t>(Stage::count)> budgets;
    budgets.fill({50000,5000,6000}); Governor g(budgets);
    CHECK(g.grant(Stage::ocr,6000,0)); CHECK(g.balance(Stage::ocr)==-1000);
    CHECK(!g.grant(Stage::ocr,1,0)); CHECK(!g.grant(Stage::ocr,6001,1000000));
    CHECK(g.grant(Stage::capture,5000,0)); CHECK(g.admitted(Stage::ocr)==6000);
    CHECK(g.grant(Stage::ocr,1000,20000));
    for(int i=0;i<3;++i)g.completion(Stage::ocr,100,1000); CHECK(g.throttle()==0.5);
    for(int i=0;i<32;++i)g.completion(Stage::ocr,100,100); CHECK(g.throttle()==1);
    throws([&]{g.completion(Stage::ocr,0,1);});
}
void hashes_cache_precision() {
    CHECK(hex_digest(sha256(bytes("abc")))=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hex_digest(sha256({}))=="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const auto digest=sha256(bytes("fixture")); CHECK(parse_digest(hex_digest(digest))==digest);
    throws([]{(void)parse_digest("oops");});
    ContentCache cache(2,4096); cache.privacy_generation(1);
    ContentKey key;key.pixels=digest;key.policy=1;key.width=10;key.height=10;
    CHECK(cache.put(key,{u"fixture",{0.9F}})); CHECK(cache.find(key,digest));
    auto changed=key; changed.dictionary[0]=1; CHECK(!cache.find(changed,digest));
    changed=key;changed.geometry[0]=1;CHECK(!cache.find(changed,digest));
    CHECK(!cache.find(key,sha256(bytes("collision fixture"))));
    cache.privacy_generation(2);CHECK(!cache.find(key,digest));CHECK(!cache.put(key,{u"late",{}}));CHECK(cache.bytes()==0);
    CHECK(select_precision(8,Refusal::none,true).precision==Precision::bf16);
    CHECK(select_precision(7,Refusal::none,true).precision==Precision::fp32);
    CHECK(select_precision(8,Refusal::unsupported_bf16,true).precision==Precision::fp32);
    CHECK(select_precision(8,Refusal::device_fault,true).retire_epoch);
    CHECK(select_precision(8,Refusal::uncertain_completion,true).precision==Precision::unavailable);
    CHECK(select_precision(8,Refusal::corrupt_artifact,true).precision==Precision::unavailable);
}
void atomic_publication() {
    const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root=std::filesystem::path(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\artifact-tests") /
        (std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(stamp));
    const std::string payload="private synthetic artifact fixture";
    ArtifactIdentity id{sha256(bytes("fixed recipe/runtime/model/gpu")),sha256(bytes(payload)),payload.size()};
    std::atomic<unsigned> created{},same{},refused{};
    std::vector<std::thread> writers;
    for(int i=0;i<8;++i)writers.emplace_back([&]{
        const auto p=publish_artifact(root,id,bytes(payload),1024);
        if(p==Publication::created)++created;else if(p==Publication::identical_destination)++same;else ++refused;
    });
    for(auto& t:writers)t.join();
    if(created!=1 || same!=7 || refused!=0)
        std::cerr<<"Publication counts: created="<<created<<", identical="<<same<<", refused="<<refused<<'\n';
    CHECK(created==1 && same==7 && refused==0);
    const auto destination=root/(hex_digest(id.recipe)+"-"+hex_digest(id.content)+".plan");
    CHECK(verify_artifact(destination,id,1024)); CHECK(!verify_artifact(destination,id,1));
    // The published name is visible while the winning rename still owns
    // DELETE access. A losing publisher must wait for that handle to close.
    const auto rename_handle=CreateFileW(destination.c_str(),DELETE,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(rename_handle!=INVALID_HANDLE_VALUE);
    CHECK(!verify_artifact(destination,id,1024));
    std::thread rename_finishes([&]{Sleep(40);CloseHandle(rename_handle);});
    const auto after_rename=publish_artifact(root,id,bytes(payload),1024);
    rename_finishes.join();
    CHECK(after_rename==Publication::identical_destination);
    const auto receipt=hash_file(destination,1024);
    CHECK(receipt.content==id.content && receipt.size==payload.size());
    throws([&]{(void)hash_file(destination,payload.size()-1);});
    throws([&]{(void)hash_file(root/"missing",1024);});
    throws([&]{(void)hash_file(root,1024);});
    for(const auto size:{1U,65535U,65536U,65537U,1048575U,1048576U,1048577U,3145745U}){
        std::vector<std::byte> fixture(size);
        for(size_t i=0;i<fixture.size();++i)fixture[i]=static_cast<std::byte>((i*131+i/17)&255);
        const auto path=root/("stream-"+std::to_string(size));
        {std::ofstream file(path,std::ios::binary);file.write(reinterpret_cast<const char*>(fixture.data()),fixture.size());CHECK(file.good());}
        const auto measured=hash_file(path,size);
        CHECK(measured.size==size && measured.content==sha256(fixture));
        // A tail change must be observed, including beyond the read buffer.
        {std::fstream file(path,std::ios::in|std::ios::out|std::ios::binary);file.seekp(size-1);const auto changed=static_cast<char>((static_cast<unsigned>(fixture.back())+1)&255);file.put(changed);CHECK(file.good());}
        CHECK(hash_file(path,size).content!=measured.content);
    }
    {std::ofstream empty(root/"empty",std::ios::binary);}
    throws([&]{(void)hash_file(root/"empty",1024);});
    const auto locked=CreateFileW(destination.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(locked!=INVALID_HANDLE_VALUE);
    throws([&]{(void)hash_file(destination,1024);});
    CHECK(publish_artifact(root,id,bytes(payload),1024)==Publication::refused);
    CloseHandle(locked);
    auto bad=id;bad.content[0]^=1; CHECK(publish_artifact(root,bad,bytes(payload),1024)==Publication::refused);
    {std::ofstream file(destination,std::ios::binary|std::ios::trunc);file<<"tampered";}
    CHECK(!verify_artifact(destination,id,1024));
    CHECK(publish_artifact(root,id,bytes(payload),1024)==Publication::refused);
    std::cout<<"Retained synthetic artifact evidence: "<<root.string()<<'\n';
}
void tracing() {
    TraceRing<3> ring;unsigned reads=0;
    ring.record({},[&]{++reads;return 1ULL;});CHECK(reads==0 && ring.snapshot().empty());
    ring.enabled(true);
    for(std::uint64_t i=1;i<=5;++i)ring.record({},[&]{return i;});
    const auto retained=ring.snapshot();CHECK(retained.size()==3 && retained.front().ticks==3 && retained.back().ticks==5);
}
void canonical_color() {
    using namespace okuread::color;
    CHECK(srgb_from_linear(0)==0 && srgb_from_linear(1)==255);
    CHECK(srgb_from_linear(0.0031308F)==10 && srgb_from_linear(0.18F)==118);
    CHECK(sdr_white_nits(1000)==80 && sdr_white_nits(2500)==200);
    CHECK(canonical_scrgb({2.5F,2.5F,2.5F,1},{200,Alpha::opaque,{}})==Bgra{255,255,255,255});
    CHECK(canonical_scrgb({-1,0,2,1},{})==Bgra{255,0,0,255});
    CHECK(canonical_scrgb({1,1,1,0},{80,Alpha::straight,{0,0,0,1}})==Bgra{0,0,0,255});
    for(unsigned value=0;value<256;++value) {
        const auto b=static_cast<std::uint8_t>(value);
        const auto linear=overlay_scrgb({b,b,b,255},200);
        const auto recovered=canonical_scrgb(linear,{200,Alpha::opaque,{}});
        CHECK(std::abs(static_cast<int>(recovered.r)-static_cast<int>(value))<=1);
        CHECK(canonical_bgra8({b,b,b,64},{})==Bgra{b,b,b,255});
    }
}
void attention() {
    AttentionPoint point{{-200,50},CoordinateConfidence::unknown,1,1};
    CHECK(!point.qualified(1)); point.confidence=CoordinateConfidence::qualified_desktop;
    CHECK(point.qualified(1)==Point{-200,50} && !point.qualified(2));
    HintMailbox hints;
    for(std::uint64_t i=1;i<=100000;++i)hints.push({HintKind::caret_location,1,2,i});
    auto pending=hints.take();CHECK(pending[2] && pending[2]->sequence==100000);
    pending=hints.take();CHECK(!pending[0] && !pending[1] && !pending[2]);
}
int main() {
    const std::vector<std::pair<const char*,std::function<void()>>> tests={
        {"aspect_geometry",geometry},{"lifecycle",lifecycle},{"residency",residency},{"lease_receipts",leases},
        {"scene_authority",scene_authority},{"concurrent_revocation",concurrent_revocation},{"privacy_timeout",privacy},
        {"fair_ledger",scheduler},{"total_governor",governor},{"hash_cache_precision",hashes_cache_precision},
        {"atomic_publication",atomic_publication},{"disabled_trace",tracing},{"canonical_color",canonical_color},{"bounded_attention",attention}};
    unsigned failed=0;
    for(const auto& [name,run]:tests) {
        try{run();std::cout<<"PASS "<<name<<'\n';}
        catch(const std::exception& e){++failed;std::cerr<<"FAIL "<<name<<": "<<e.what()<<'\n';}
    }
    std::cout<<tests.size()-failed<<"/"<<tests.size()<<" passed\n";
    return failed?1:0;
}
