#include <okuread/app/session.hpp>
#include <okuread/display/geometry.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <okuread/analysis/color.hpp>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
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

namespace {
using namespace okuread;
#define CHECK(...) do { if (!(__VA_ARGS__)) throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #__VA_ARGS__); } while(false)
template<class F> void throws(F&& f) { bool did = false; try { f(); } catch (const std::exception&) { did = true; } CHECK(did); }
std::span<const std::byte> bytes(const std::string& value) { return std::as_bytes(std::span(value.data(),value.size())); }
unsigned long process_id() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

void geometry() {
    for (int length : {1, 2, 16, 31, 32, 33, 64, 480, 959, 960, 961, 1080, 1440, 1919, 1920, 1921, 2160, 2560, 3440, 3840, 5120, 7680, 15360, 30719, 30720}) {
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
    const auto root=okuread::installation::evidence_root() / L"artifact-tests" /
        (std::to_wstring(process_id())+L"-"+std::to_wstring(stamp));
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
#ifdef _WIN32
    // The published name is visible while the winning rename still owns
    // DELETE access. A losing publisher must wait for that handle to close.
    const auto rename_handle=CreateFileW(destination.c_str(),DELETE,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(rename_handle!=INVALID_HANDLE_VALUE);
    CHECK(!verify_artifact(destination,id,1024));
    std::thread rename_finishes([&]{Sleep(5);CloseHandle(rename_handle);});
    const auto after_rename=publish_artifact(root,id,bytes(payload),1024);
    rename_finishes.join();
    CHECK(after_rename==Publication::identical_destination);
#else
    CHECK(publish_artifact(root,id,bytes(payload),1024)==Publication::identical_destination);
#endif
    const auto receipt=hash_file(destination,1024);
    CHECK(receipt.content==id.content && receipt.size==payload.size());
    throws([&]{(void)hash_file(destination,payload.size()-1);});
    throws([&]{(void)hash_file(root/"missing",1024);});
    throws([&]{(void)hash_file(root,1024);});
    for(const auto size:{1U,65535U,65536U,65537U,1048575U,1048576U,1048577U}){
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
#ifdef _WIN32
    const auto locked=CreateFileW(destination.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(locked!=INVALID_HANDLE_VALUE);
    throws([&]{(void)hash_file(destination,1024);});
    CHECK(publish_artifact(root,id,bytes(payload),1024)==Publication::refused);
    CloseHandle(locked);
#else
    // Linux cannot deny writers. It refuses links and special files in their
    // place, and never replaces a published name.
    const auto link=root/"link.plan";
    std::filesystem::create_symlink(destination,link);
    throws([&]{(void)hash_file(link,1024);});
    CHECK(!verify_artifact(link,id,1024));
    const auto fifo=root/"fifo";
    CHECK(::mkfifo(fifo.c_str(),0600)==0);
    throws([&]{(void)hash_file(fifo,1024);}); // refused without blocking
    std::filesystem::create_directories(root/"real-root");
    std::filesystem::create_directory_symlink(root/"real-root",root/"linked-root");
    CHECK(publish_artifact(root/"linked-root",id,bytes(payload),1024)==Publication::refused);
    CHECK(publish_artifact(root/"linked-root/",id,bytes(payload),1024)==Publication::refused);
    CHECK(publish_artifact(root/"linked-root"/".",id,bytes(payload),1024)==Publication::refused);
    CHECK(std::filesystem::is_empty(root/"real-root"));
    std::filesystem::create_directory_symlink(root/"missing-root",root/"dangling-root");
    CHECK(publish_artifact(root/"dangling-root",id,bytes(payload),1024)==Publication::refused);
    CHECK(!std::filesystem::exists(root/"missing-root"));
    auto other=id;other.recipe[0]^=1;
    const auto other_destination=root/(hex_digest(other.recipe)+"-"+hex_digest(other.content)+".plan");
    std::filesystem::create_symlink(destination,other_destination);
    CHECK(publish_artifact(root,other,bytes(payload),1024)==Publication::refused);
    CHECK(std::filesystem::is_symlink(other_destination));
#endif
    auto bad=id;bad.content[0]^=1; CHECK(publish_artifact(root,bad,bytes(payload),1024)==Publication::refused);
    {std::ofstream file(destination,std::ios::binary|std::ios::trunc);file<<"tampered";}
    CHECK(!verify_artifact(destination,id,1024));
    CHECK(publish_artifact(root,id,bytes(payload),1024)==Publication::refused);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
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
} // namespace
int main() {
    const std::vector<std::pair<const char*,std::function<void()>>> tests={
        {"aspect_geometry",geometry},{"lifecycle",lifecycle},{"residency",residency},
        {"hash_cache_precision",hashes_cache_precision},{"atomic_publication",atomic_publication},
        {"canonical_color",canonical_color}};
    unsigned failed=0;
    for(const auto& [name,run]:tests) {
        try{run();std::cout<<"PASS "<<name<<'\n';}
        catch(const std::exception& e){++failed;std::cerr<<"FAIL "<<name<<": "<<e.what()<<'\n';}
    }
    std::cout<<tests.size()-failed<<"/"<<tests.size()<<" passed\n";
    return failed?1:0;
}
