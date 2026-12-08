// Generated glyphs only. The entry guard precedes GDI or thread creation.
// No HWND, capture, input, saved text or saved pixels.
#include "block_visual.hpp"
#include "drawing_blocks.hpp"
#include "isolated_desktop.hpp"
#include <chrono>
#include <cstdio>
#include <string_view>

using namespace okuread::reading_fixture;
namespace n = okuread::reading_fixture::native;

namespace
{
struct Fixture
{
    SourceLines source;
    std::vector<ReadingBlock> blocks;
    explicit Fixture(unsigned count = 64)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            SourceWord word{{-180, -80 + static_cast<int>(i) * 70, 1000, 64},
                            L"Reading" + std::to_wstring(i), 0x123456, 0xeeeeee, true};
            word.has_quad = true;
            word.quad = {2, 0, 1000, 2, 998, 64, 0, 62};
            word.drawing = SourceWord::Drawing::tilted;
            source.lines.push_back({{-200, -100, 1200, 5000}, {std::move(word)}});
            source.lines.back().validate();
            blocks.push_back({{i}, source.lines.back().bounds(), {}});
        }
    }
    n::BlockVisuals visuals() const
    {
        n::BlockVisuals result;
        for (const auto &block : blocks)
            result.push_back(std::make_unique<n::BlockVisual>(source, block, n::Appearance::source_colors, true));
        return result;
    }
};
HFONT font()
{
    const auto result = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(result != nullptr, "Raster test font failed.");
    return result;
}
DWORD handles()
{
    DWORD count{};
    n::demand(GetProcessHandleCount(GetCurrentProcess(), &count) != FALSE, "Handle inventory failed.");
    return count;
}
void equal(const n::BlockVisuals &a, const n::BlockVisuals &b)
{
    n::demand(a.size() == b.size(), "Raster count changed.");
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const auto pixels = static_cast<std::size_t>(a[i]->bitmap.width) * a[i]->bitmap.height;
        n::demand(a[i]->ink == b[i]->ink && std::equal(a[i]->bitmap.pixels, a[i]->bitmap.pixels + pixels, b[i]->bitmap.pixels),
                  "Raster pool recovery changed pixels.");
    }
}
void four_worker_equivalence(HFONT shared)
{
    const Fixture fixture;
    auto reference=fixture.visuals(),parallel=fixture.visuals();
    n::RasterWorkspace serial;
    for(auto& visual:reference)visual->rasterize(shared,&serial);
    n::RasterPool pool(4);
    n::demand(pool.size()==4,"Four-worker pool did not start.");
    for(unsigned cycle=0;cycle<4;++cycle) {
        (void)n::rasterize_visuals(parallel,shared,&pool,false,serial,[] {return true;});
        equal(reference,parallel);
    }
    std::puts("{\"event\":\"four_worker_pixels\",\"passed\":true,\"cycles\":4,\"blocks\":64}");
}
void startup_failure()
{
    { n::RasterPool warm(2); }
    const auto before = handles();
    unsigned injected{};
    for (unsigned i = 0; i < 32; ++i)
    {
        n::RasterPool pool(4, 4, [&](unsigned index) {
            if (index == 1 + i % 3)
            {
                ++injected;
                if (i % 2)
                    throw std::bad_alloc();
                throw 17;
            }
        });
        n::demand(pool.size() == 0, "Partial constructor failure retained threads.");
    }
    n::demand(injected == 32 && handles() == before, "Partial startup leaked a handle or missed the fault.");
    std::printf("{\"event\":\"raster_partial_start\",\"passed\":true,\"faults\":%u,\"handles\":%lu}\n", injected, before);
}
void probe_failure(HFONT shared)
{
    const Fixture fixture(2);
    auto visuals = fixture.visuals();
    n::RasterPool pool(2);
    const auto before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    unsigned observed{};
    for (unsigned i = 0; i < 32; ++i)
    {
        n::RasterWorkspace serial;
        bool threw{};
        try
        {
            (void)n::rasterize_visuals(visuals, shared, &pool, false, serial, [&]() -> bool {
                // The callback must land inside classification while its HDC
                // is live, rather than after the normal-path manual cleanup.
                n::demand(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == before + 1,
                          "Glyph probe fault did not occur while its HDC was live.");
                ++observed;
                throw std::bad_alloc();
            });
        }
        catch (const std::bad_alloc &)
        {
            threw = true;
        }
        n::demand(threw && GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == before,
                  "Classification exception leaked its HDC or escaped incorrectly.");
    }
    n::demand(observed == 32, "Classification fault was not exercised.");
    std::printf("{\"event\":\"raster_probe_unwind\",\"passed\":true,\"faults\":%u,\"gdi\":%lu}\n", observed, before);
}
void source_index_contract(HFONT shared)
{
    const Fixture fixture(4);
    auto reference=fixture.visuals(),direct=fixture.visuals();
    n::RasterWorkspace scratch;
    for(std::size_t i=0;i<direct.size();++i) {
        reference[i]->rasterize(shared,&scratch);
        direct[i]->clear();
        direct[i]->ink=direct[i]->draw_line(i,shared,n::RasterPalette::current(),scratch);
    }
    equal(reference,direct);
    bool rejected{};
    try{(void)direct.back()->draw_line(0,shared,n::RasterPalette::current(),scratch);}
    catch(const std::runtime_error&){rejected=true;}
    n::demand(rejected,"A line from another chunk was not rejected.");
    std::puts("{\"event\":\"raster_source_indices\",\"passed\":true,\"original_ids\":4,\"foreign_id_rejected\":true,\"pixels_equal\":true}");
}
void checkpoint_failure(HFONT shared)
{
    n::RasterPool pool(2);
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    unsigned active_faults{};
    for (unsigned repeat = 0; repeat < 24; ++repeat)
    {
        auto fixture = std::make_unique<Fixture>();
        auto visuals = fixture->visuals();
        const auto owned_font = font();
        n::RasterJob job(visuals.size());
        job.font = owned_font;
        job.colors = n::RasterPalette::current();
        for (std::size_t i = 0; i < visuals.size(); ++i)
        {
            visuals[i]->clear();
            job.tasks.push_back({visuals[i].get(), i, i, i});
        }
        n::demand(PostThreadMessageW(GetCurrentThreadId(), WM_APP + 197, 0, 0) != FALSE, "Raster pump trigger failed.");
        bool threw{};
        try
        {
            pool.run(job, true, [&]() -> bool {
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {}
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!job.next.load() && std::chrono::steady_clock::now() < end)
                    std::this_thread::yield();
                n::demand(job.next.load() > 0 && job.next.load() < job.tasks.size(),
                          "Checkpoint fault missed active unfinished work.");
                ++active_faults;
                throw std::bad_alloc();
            });
        }
        catch (const std::bad_alloc &)
        {
            threw = true;
        }
        n::demand(threw && job.revoked.load(), "Checkpoint exception was lost or did not revoke.");
        const auto stopped = job.next.load();
        // Destroy all worker inputs immediately. ASan diagnoses a late read;
        // the subsequent job also detects a stale active-job pointer.
        visuals.clear();
        fixture.reset();
        DeleteObject(owned_font);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        n::demand(job.next.load() == stopped, "Workers still touched the job after checkpoint unwind.");
    }
    const Fixture healthy(8);
    auto serial_visuals = healthy.visuals(), parallel_visuals = healthy.visuals();
    n::RasterWorkspace serial, unused;
    (void)n::rasterize_visuals(serial_visuals, shared, nullptr, false, serial, {});
    (void)n::rasterize_visuals(parallel_visuals, shared, &pool, false, unused, {});
    equal(serial_visuals, parallel_visuals);
    n::demand(active_faults == 24, "Checkpoint faults were not all active.");
    std::printf("{\"event\":\"raster_checkpoint_unwind\",\"passed\":true,\"active_faults\":%u,\"reused_exactly\":true}\n", active_faults);
}
void scratch_accounting(HFONT shared)
{
    n::RasterWorkspace scratch;
    scratch.acquire_line(512, 128);
    scratch.acquire(256, 256);
    scratch.clear_masks(65536);
    scratch.natural_ink.resize(32);
    scratch.points.resize(4096);
    scratch.kinds.resize(4096);
    scratch.note_peak();
    const auto expected = std::size_t(512 * 128 + 256 * 256) * 4 + scratch.coverage.capacity() + scratch.paper.capacity() +
                          scratch.natural_ink.capacity() * sizeof(SourceBox) + scratch.points.capacity() * sizeof(POINT) +
                          scratch.kinds.capacity() * sizeof(BYTE);
    n::demand(scratch.peak_bytes == expected, "Retained path or mask scratch was omitted.");
    const Fixture fixture(16);
    auto serial_visuals = fixture.visuals(), parallel_visuals = fixture.visuals();
    n::RasterPool pool(2);
    n::RasterWorkspace serial, unused;
    (void)n::rasterize_visuals(serial_visuals, shared, nullptr, false, serial, {});
    const auto totals = n::rasterize_visuals(parallel_visuals, shared, &pool, false, unused, {});
    equal(serial_visuals, parallel_visuals);
    n::demand(totals.workers == 2 && totals.workspace_peak_bytes > 0 &&
              totals.peak_bytes >= totals.workspace_peak_bytes && totals.peak_bytes <= 2 * totals.workspace_peak_bytes,
              "Concurrent scratch is not a sum of worker maxima.");
    std::printf("{\"event\":\"raster_scratch_accounting\",\"passed\":true,\"retained_payload\":%zu,\"worker_max\":%zu,\"concurrent_upper\":%zu}\n",
                expected, totals.workspace_peak_bytes, totals.peak_bytes);
}
void anchored_word_pixels(HFONT shared)
{
    SourceLines source{{{{0,0,900,200},{{{100,30,150,36},L"Steady",0,0xffffff,true},
                                      {{400,30,120,36},L"1000",0,0xffffff,true}}}}};
    for(auto& word:source.lines[0].words){
        word.has_quad=true;
        const auto width=static_cast<float>(word.box.width),height=static_cast<float>(word.box.height);
        word.quad={0,0,width,0,width,height,0,height};
    }
    const auto paint=[&](const SourceLines& value){
        n::BlockVisuals result;
        result.push_back(std::make_unique<n::BlockVisual>(value,ReadingBlock{{0},value.lines[0].bounds(),{}},n::Appearance::source_colors));
        n::RasterWorkspace scratch;
        (void)n::rasterize_visuals(result,shared,nullptr,false,scratch,{});
        return result;
    };
    const auto baseline=paint(source);
    for(unsigned cycle=0;cycle<32;++cycle){
        auto fresh=source;
        auto& steady=fresh.lines[0].words[0];
        steady.box.x+=cycle%2?48:-48;
        for(auto& corner:steady.quad)corner+=cycle%2?.125F:-.125F;
        fresh.lines[0].words[1].text=std::to_wstring(1001+cycle);
        n::demand(stabilize_overlay(source,fresh)==1,"Fresh word jitter was not anchored.");
        const auto repainted=paint(fresh);
        const auto box=source.lines[0].words[0].box;
        for(int y=box.y;y<box.bottom();++y)for(int x=box.x;x<box.right();++x){
            const auto pixel=[&](const n::BlockVisual& visual){return visual.bitmap.pixels[
                static_cast<std::size_t>(y-visual.block.bounds.y)*visual.block.bounds.width+x-visual.block.bounds.x];};
            n::demand(pixel(*baseline[0])==pixel(*repainted[0]),"An unchanged anchored word changed its actual generated pixels.");
        }
    }
    std::puts("{\"event\":\"raster_word_anchor\",\"passed\":true,\"cycles\":32,\"jitter_pixels\":48,\"unchanged_pixels_identical\":true,\"changing_neighbour\":true,\"fractional_quads\":true}");
}
void grouping_keeps_pixels(HFONT shared)
{
    SourceLines source;
    const SourceBox monitor{-200,-100,1200,700};
    for(unsigned i=0;i<6;++i){
        SourceWord word{{-150+static_cast<int>(i%2)*160,-60+static_cast<int>(i/2)*70,130,42},
                        i%2?L"Caption":L"Reading",0x345678,0xffffff,true};
        if(i%3==0)word.drawing=SourceWord::Drawing::approximate;
        if(i%3==1){word.has_quad=true;word.quad={1,1,129,2,128,41,0,40};}
        source.lines.push_back({monitor,{std::move(word)}});
    }
    source.validate();
    const auto blocks=drawing_blocks(source,reading_blocks(source));
    n::BlockVisuals packed;
    for(const auto& block:blocks){
        packed.push_back(std::make_unique<n::BlockVisual>(source,block,n::Appearance::source_colors,true));
        packed.back()->rasterize(shared);
    }
    std::size_t checked{};
    for(const auto& line:source.lines){
        n::Surface expected(line,n::Appearance::source_colors,true);expected.rasterize(shared);
        const auto box=line.bounds();
        for(int y=box.y;y<box.bottom();++y)for(int x=box.x;x<box.right();++x){
            unsigned actual{};
            for(const auto& visual:packed){const auto b=visual->block.bounds;
                if(x<b.x || x>=b.right() || y<b.y || y>=b.bottom())continue;
                const auto pixel=visual->bitmap.pixels[static_cast<std::size_t>(y-b.y)*b.width+x-b.x];
                if(pixel){n::demand(!actual,"Packed drawing changed overlapping source pixels.");actual=pixel;}
            }
            n::demand(actual==expected.bitmap.pixels[static_cast<std::size_t>(y-box.y)*box.width+x-box.x],
                      "Reading grouping changed actual rendered source pixels.");
            ++checked;
        }
    }
    std::printf("{\"event\":\"grouping_pixel_invariance\",\"passed\":true,\"pixels\":%zu,\"source_lines\":6,\"negative_origin\":true}\n",checked);
}
}
int main(int argc, char **argv)
{
    if (!okuread::prototype::on_isolated_test_desktop())
        return 77;
    HFONT shared{};
    try
    {
        const std::string_view mode = argc > 1 ? argv[1] : "all";
        shared = font();
        if (mode == "all" || mode == "--startup") startup_failure();
        if (mode == "all" || mode == "--probe") probe_failure(shared);
        if (mode == "all") source_index_contract(shared);
        if (mode == "all") four_worker_equivalence(shared);
        if (mode == "all") anchored_word_pixels(shared);
        if (mode == "all") grouping_keeps_pixels(shared);
        if (mode == "all" || mode == "--checkpoint") checkpoint_failure(shared);
        if (mode == "all" || mode == "--scratch") scratch_accounting(shared);
        DeleteObject(shared);
        return 0;
    }
    catch (const std::exception &)
    {
        n::report_failure();
        if (shared) DeleteObject(shared);
        return 1;
    }
    catch (...)
    {
        n::report_failure();
        if (shared) DeleteObject(shared);
        return 1;
    }
}
