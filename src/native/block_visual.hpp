#pragma once
#include "overlay_surface.hpp"
#include "drawing_blocks.hpp"
#include "retained_overlay.hpp"
#include <condition_variable>
#include <iterator>
#include <functional>
#include <mutex>
#include <thread>

#ifndef OKUREAD_RASTER_LINK_ORDER
#define OKUREAD_RASTER_LINK_ORDER 1
#endif
#ifndef OKUREAD_PUBLICATION_OVERLAP
#define OKUREAD_PUBLICATION_OVERLAP 1
#endif

namespace okuread::reading_fixture::native
{
// One drawing HWND per bounded packed allocation. Rasterize the source-line glyph
// path into a scratch buffer, then compose generated glyphs at physical source
// offsets. No captured image, screen DC, UIA call or inference is involved.
struct BlockVisual : OwnedReadingBlock
{
    Appearance appearance;
    bool text_only{};
    // Decision 0026. Set before rasterizing; covered_words counts the words filled.
    PaperCover cover{PaperCover::none};
    std::atomic<unsigned> covered_words{};
    Bitmap bitmap;
    RasterPalette colors{};
    HWND plane{};
    HRGN words{};
    std::optional<RECT> clipped;
    unsigned rasterizations{}, ink{};
    long long present_us{};
    // Round 9: words drawn without letters that were read twice (local line,
    // word, drawing). Found against the whole source, where the second
    // recognition lives; the owned source copy itself stays unchanged.
    struct TrimmedWord
    {
        std::size_t line{}, word{};
        SourceWord drawing;
    };
    std::vector<TrimmedWord> trimmed;
    // Round 9: drawn word boxes of other blocks inside this one's bounds. A
    // cover pixel there is that word's to cover (another window may lie above).
    std::vector<SourceBox> foreign;
    BlockVisual(const SourceLines &value, const ReadingBlock &paragraph, Appearance style, bool transparent_paper = false)
        : OwnedReadingBlock(value,paragraph), appearance(style), text_only(transparent_paper), bitmap(paragraph.bounds)
    {
        for (std::size_t i = 0; i < paragraph.lines.size(); ++i)
            for (std::size_t w = 0; w < value.lines[paragraph.lines[i]].words.size(); ++w)
                if (auto drawing = drawing_trimmed_word(value, paragraph.lines[i], w))
                    trimmed.push_back({i, w, std::move(*drawing)});
        const auto b = paragraph.bounds;
        for (std::size_t line = 0; line < value.lines.size(); ++line)
        {
            if (std::find(paragraph.lines.begin(), paragraph.lines.end(), line) != paragraph.lines.end())
                continue;
            for (std::size_t w = 0; w < value.lines[line].words.size(); ++w)
            {
                const auto o = value.lines[line].words[w].box;
                if (o.x < b.right() && b.x < o.right() && o.y < b.bottom() && b.y < o.bottom() && word_is_drawn(value, line, w))
                    foreign.push_back(o);
            }
        }
    }
    ~BlockVisual()
    {
        if (plane && IsWindow(plane))
            DestroyWindow(plane);
        if (words)
            DeleteObject(words);
    }
    void clear()
    {
        const auto began = RasterProfile::now();
        struct Span { long long began; ~Span() { RasterProfile::get().add(RasterProfile::clear, began); } } span{began};
        std::fill_n(bitmap.pixels, static_cast<std::size_t>(block.bounds.width) * block.bounds.height, 0U);
        ink = 0;
        covered_words.store(0, std::memory_order_relaxed);
    }
    // Writes only this line's word boxes in bitmap; validated source words do
    // not overlap, so distinct lines write distinct memory.
    unsigned draw_line(std::size_t index, HFONT font, RasterPalette palette, RasterWorkspace &scratch,
                       const std::atomic<bool> *revoked = nullptr, const GlyphFontSet *weight_fonts = nullptr)
    {
        const auto b = block.bounds;
        // RasterJob's line id remains the ORIGINAL batch index. A retained
        // chunk owns compact local storage, so translate before any access.
        failure_context.line = static_cast<unsigned>(index + 1);
        const auto found=std::find(source_indices.begin(),source_indices.end(),index);
        demand(found!=source_indices.end(),"Raster line is outside its owned chunk.");
        const auto local_idx = static_cast<std::size_t>(found - source_indices.begin());
        const auto &original = source.lines[local_idx];
        SourceLine filtered{original.monitor, {}};
        const auto trim_of = [&](std::size_t w) -> const SourceWord * {
            for (const auto &t : trimmed)
                if (t.line == local_idx && t.word == w)
                    return &t.drawing;
            return nullptr;
        };
        bool mixed{};
        for (std::size_t w = 0; w < original.words.size(); ++w)
            if (!word_is_drawn(source, local_idx, w) || trim_of(w))
            {
                mixed = true;
                break;
            }
        if (mixed)
            for (std::size_t w = 0; w < original.words.size(); ++w)
                if (word_is_drawn(source, local_idx, w))
                {
                    // Round 9: a word drawn without letters read twice (drawing only).
                    const auto *drawing = trim_of(w);
                    filtered.words.push_back(drawing ? *drawing : original.words[w]);
                }
        const auto &line = mixed ? filtered : original;
        demand(!line.words.empty(), "A reading-only line entered a drawing allocation.");
        const auto local = line.bounds();
        auto &canvas = scratch.acquire_line(local.width, local.height);
        const auto line_ink = rasterize_line(line, appearance, text_only, palette, font, canvas, scratch, revoked, weight_fonts, cover, &covered_words, source.lines);
        const auto copy_began = RasterProfile::now();
        // Copy original word boxes only; a line's transparent gap must
        // never erase another line in an interleaved paragraph.
        for (const auto &word : line.words)
            for (int y = word.box.y; y < word.box.bottom(); ++y)
                std::copy_n(canvas.pixels + static_cast<std::size_t>(y - local.y) * canvas.width +
                                word.box.x - local.x,
                            word.box.width,
                            bitmap.pixels + static_cast<std::size_t>(y - b.y) * b.width + word.box.x - b.x);
        RasterProfile::get().add(RasterProfile::copy, copy_began);
        return line_ink;
    }
    // Round 9 (decision 0026): the part of each drawn word's cover outside its
    // own box (the padding around a tight box, the original place of a trimmed
    // or moved drawing) goes under what this block holds, once all its lines
    // are drawn. A pixel inside another drawn word's box is that word's.
    void paint_covers()
    {
        if (cover != PaperCover::ink || !text_only || appearance != Appearance::source_colors)
            return;
        const auto b = block.bounds;
        std::vector<SourceBox> drawn(foreign);
        std::vector<std::pair<std::size_t, std::size_t>> covered;
        for (const auto line : block.lines)
            for (std::size_t w = 0; w < source.lines[line].words.size(); ++w)
                if (word_is_drawn(source, line, w))
                {
                    const auto &word = source.lines[line].words[w];
                    drawn.push_back(word.box);
                    if (word.has_colors && word.ink_cover)
                        covered.emplace_back(line, w);
                }
        const auto inside = [](SourceBox box, int x, int y) {
            return x >= box.x && y >= box.y && x < box.right() && y < box.bottom();
        };
        std::vector<SourceBox> others;
        for (const auto &[line, w] : covered)
        {
            const auto &word = source.lines[line].words[w];
            const auto r = cover_rectangle(word);
            others.clear();
            for (const auto &o : drawn)
                if (!(o.x == word.box.x && o.y == word.box.y && o.width == word.box.width && o.height == word.box.height) &&
                    o.x < r.right() && r.x < o.right() && o.y < r.bottom() && r.y < o.bottom())
                    others.push_back(o);
            word.ink_cover->each_masked_if(
                [&](unsigned mx, unsigned my) {
                    const int x = r.x + static_cast<int>(mx), y = r.y + static_cast<int>(my);
                    return !inside(word.box, x, y) && inside(b, x, y) &&
                           std::none_of(others.begin(), others.end(), [&](SourceBox o) { return inside(o, x, y); });
                },
                [&](unsigned mx, unsigned my, std::uint32_t fill) {
                    const int x = r.x + static_cast<int>(mx), y = r.y + static_cast<int>(my);
                    under_cover(bitmap.pixels[static_cast<std::size_t>(y - b.y) * b.width + x - b.x], fill);
                });
        }
    }
    void present(long long began)
    {
        LARGE_INTEGER end{}, frequency{};
        QueryPerformanceFrequency(&frequency);
        if (plane)
        {
            const auto publish_began = RasterProfile::now();
            bitmap.publish(plane, block.bounds);
            RasterProfile::get().add(RasterProfile::present, publish_began);
        }
        ++rasterizations;
        QueryPerformanceCounter(&end);
        present_us = (end.QuadPart - began) * 1000000 / frequency.QuadPart;
        if (plane)
        {
            SetPropW(plane, L"OkuReadLines.Ink", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ink)));
            SetPropW(plane, L"OkuReadLines.Rasterizations",
                     reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rasterizations)));
            SetPropW(plane, L"OkuReadLines.PresentUs", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(present_us)));
            SetPropW(plane, L"OkuReadLines.CoveredWords",
                     reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(covered_words.load(std::memory_order_relaxed))));
        }
    }
    void rasterize(HFONT font, RasterWorkspace *workspace = nullptr, const std::function<bool()> &checkpoint = {},
                   const GlyphFontSet *weight_fonts = nullptr)
    {
        LARGE_INTEGER began{};
        QueryPerformanceCounter(&began);
        RasterWorkspace local;
        auto &scratch = workspace ? *workspace : local;
        colors = RasterPalette::current();
        clear();
        for (const auto index : block.lines)
        {
            if (checkpoint && !checkpoint())
                throw std::runtime_error("Publication revoked.");
            ink += draw_line(source_indices[index], font, colors, scratch, nullptr, weight_fonts);
        }
        paint_covers();
        present(began.QuadPart);
    }
    void create_plane(HWND owner, unsigned index, bool screenshots = true, WindowTiming *timing = nullptr)
    {
        auto phase=timing?WindowTiming::now():0;
        const auto b = block.bounds;
        plane =
            CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, plane_class, L"",
                            WS_POPUP, b.x, b.y, b.width, b.height, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        demand(plane != nullptr, "Native paragraph drawing plane failed.");
        SetPropW(plane, L"OkuReadBlocks.VisualIndex", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(index + 1)));
        if(timing)timing->mark(WindowTiming::visual_create,phase);
        demand(SetWindowDisplayAffinity(plane, screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE) != FALSE,
               "Native paragraph drawing screenshot policy failed.");
        if(timing)timing->mark(WindowTiming::visual_policy,phase);
        std::vector<RECT> boxes;
        for (const auto line : block.lines)
            for (std::size_t w = 0; w < source.lines[line].words.size(); ++w)
                if (word_is_drawn(source, line, w))
                {
                    const auto &word = source.lines[line].words[w];
                    boxes.push_back({word.box.x - b.x, word.box.y - b.y, static_cast<int>(word.box.right() - b.x),
                                     static_cast<int>(word.box.bottom() - b.y)});
                    // Round 9: the cover rectangle shows only with the option on;
                    // off, its pixels are transparent.
                    if (word.has_colors && word.ink_cover)
                    {
                        const auto r = cover_rectangle(word);
                        boxes.push_back({std::max(0, r.x - b.x), std::max(0, r.y - b.y),
                                         static_cast<int>(std::min(r.right(), b.right()) - b.x),
                                         static_cast<int>(std::min(r.bottom(), b.bottom()) - b.y)});
                    }
                }
        words = words_region(boxes);
        demand(words != nullptr, "Native paragraph drawing region failed.");
        if(timing)timing->mark(WindowTiming::visual_region,phase);
    }
    void exclude(RECT controls)
    {
        const auto b = block.bounds;
        (void)clip_words(plane,b,words,controls,clipped);
    }
    void hide() noexcept
    {
        if (plane)
            ShowWindow(plane, SW_HIDE);
    }
};
using BlockVisuals = std::vector<std::unique_ptr<BlockVisual>>;
// Generated-glyph lines of one publication, in source order. All pointers stay
// valid and unchanged until RasterPool::run has returned: run waits for every
// worker to leave the job, including after revocation.
struct RasterJob
{
    struct Task
    {
        BlockVisual *visual;
        std::size_t slot, line, order;
    };
    std::vector<Task> tasks;
    std::vector<std::atomic<unsigned>> ink;
    HFONT font{};
    const GlyphFontSet *weight_fonts{};
    RasterPalette colors{};
    std::atomic<std::size_t> next{};
    std::atomic<bool> revoked{}, failed{}, claimed{};
    // GDI font linking is not pixel-stable under concurrent text output: a
    // linked word changed pixels with two workers, also with per-worker fonts,
    // and never serially. Its first use in a process can also differ from later
    // uses, so such lines keep source order. A single job runs on one worker,
    // with no other text in progress, and stops before limit.
    bool single{};
    std::size_t limit{SIZE_MAX};
    std::mutex failure_lock;
    std::size_t failure_order{SIZE_MAX};
    std::exception_ptr failure;
    FailureContext failure_where;
    std::atomic<std::size_t> peak_bytes{}, scratch_upper_bytes{};
    std::atomic<unsigned> allocations{};
    explicit RasterJob(std::size_t visuals) : ink(visuals) {}
    bool ended(std::size_t order) const noexcept { return order >= tasks.size() || tasks[order].order >= limit; }
};
// Parks a bounded set of raster threads. A parked thread holds no glyph data:
// each worker's HDC, DIBs and masks live only for the job, on that worker. A
// worker uses GDI and its own scratch; HWND, UIA and publication stay on the
// GUI thread. Any partial start failure joins the started threads and falls
// back to serial. A completion event is owned even during constructor unwind.
class RasterPool
{
  public:
    static constexpr unsigned maximum_workers = 4;
    explicit RasterPool(unsigned workers, unsigned test_start_limit = maximum_workers,
                        const std::function<void(unsigned)> &before_start = {})
    {
        const auto count = std::min({workers, maximum_workers, test_start_limit});
        // Allocate thread storage before starting any thread or owning a raw
        // event, so vector growth cannot unwind through a joinable thread.
        threads_.reserve(count);
        done_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        demand(done_ != nullptr, "Native raster completion event failed.");
        try
        {
            for (unsigned i = 0; i < count; ++i)
            {
                if (before_start)
                    before_start(i);
                threads_.emplace_back([this] { work(); });
            }
        }
        catch (...)
        {
            stop_workers();
            threads_.clear();
        }
    }
    RasterPool(const RasterPool &) = delete;
    RasterPool &operator=(const RasterPool &) = delete;
    ~RasterPool() { stop_workers(); }
    unsigned size() const noexcept { return static_cast<unsigned>(threads_.size()); }
    // Splits run() so the GUI thread can do independent hidden-window work
    // while workers rasterize. begin() releases the workers; finish() is
    // the mandatory drain: it returns only after no worker can touch the
    // job, even if a checkpoint throws. Source, font and bitmaps must stay
    // alive and unchanged between the two calls.
    void begin(RasterJob &job)
    {
        {
            std::scoped_lock lock(mutex_);
            demand(job_ == nullptr && size() != 0, "Native raster pool cannot start this job.");
            ResetEvent(done_.get());
            remaining_ = size();
            job_ = &job;
            ++generation_;
        }
        wake_.notify_all();
    }
    // pump=false performs a plain completion wait.
    void finish(RasterJob &job, bool pump, const std::function<bool()> &checkpoint)
    {
        const auto done = done_.get();
        std::exception_ptr checkpoint_failure;
        for (;;)
        {
            const auto wait = pump ? MsgWaitForMultipleObjectsEx(1, &done, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
                                   : WaitForSingleObject(done, INFINITE);
            if (wait == WAIT_OBJECT_0)
                break;
            if (wait != WAIT_OBJECT_0 + 1)
            {
                // Never leave workers reading the job, even if pumping fails.
                job.revoked.store(true);
                break;
            }
            // Authority ends now; the lines already in hand stop at their
            // next word. The caller's source, font and bitmaps stay alive.
            try
            {
                if (checkpoint && !checkpoint())
                    job.revoked.store(true);
            }
            catch (...)
            {
                checkpoint_failure = std::current_exception();
                job.revoked.store(true);
                break;
            }
        }
        {
            std::unique_lock lock(mutex_);
            finished_.wait(lock, [&] { return remaining_ == 0; });
            job_ = nullptr;
        }
        if (checkpoint_failure)
            std::rethrow_exception(checkpoint_failure);
    }
    void run(RasterJob &job, bool pump, const std::function<bool()> &checkpoint)
    {
        begin(job);
        finish(job, pump, checkpoint);
    }

  private:
    void stop_workers() noexcept
    {
        {
            std::scoped_lock lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        for (auto &thread : threads_)
            if (thread.joinable())
                thread.join();
    }
    void work()
    {
        std::uint64_t seen{};
        for (;;)
        {
            RasterJob *job{};
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return quit_ || generation_ != seen; });
                if (quit_)
                    return;
                seen = generation_;
                job = job_;
            }
            execute(*job);
            {
                std::scoped_lock lock(mutex_);
                if (--remaining_ == 0)
                {
                    SetEvent(done_.get());
                    finished_.notify_all();
                }
            }
        }
    }
    static void execute(RasterJob &job) noexcept
    {
        RasterWorkspace scratch;
        const bool mine = !job.single || !job.claimed.exchange(true);
        while (mine && !job.revoked.load() && !job.failed.load())
        {
            const auto order = job.next.fetch_add(1);
            if (job.ended(order))
                break;
            const auto &task = job.tasks[order];
            try
            {
                failure_context.block = static_cast<unsigned>(task.slot + 1);
                job.ink[task.slot] += task.visual->draw_line(task.line, job.font, job.colors, scratch, &job.revoked, job.weight_fonts);
            }
            catch (...)
            {
                std::scoped_lock lock(job.failure_lock);
                if (task.order < job.failure_order)
                {
                    job.failure_order = task.order;
                    job.failure = std::current_exception();
                    job.failure_where = failure_context;
                }
                job.failed.store(true);
            }
        }
        job.allocations += scratch.allocations;
        // Summing worker maxima bounds concurrent retained scratch, without
        // presenting one worker's maximum as the whole pool's peak.
        job.scratch_upper_bytes += scratch.peak_bytes;
        auto peak = job.peak_bytes.load();
        while (scratch.peak_bytes > peak && !job.peak_bytes.compare_exchange_weak(peak, scratch.peak_bytes))
        {
        }
    }
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_, finished_;
    RasterJob *job_{};
    std::uint64_t generation_{};
    bool quit_{};
    std::unique_ptr<void, decltype(&CloseHandle)> done_{nullptr, &CloseHandle};
    unsigned remaining_{};
};
// Parallel composition relies on validated word boxes. Refuse it, rather than
// race, for any caller that supplies overlapping ones.
inline bool drawn_words_disjoint(const BlockVisual &visual)
{
    std::vector<SourceBox> boxes;
    for (const auto line : visual.block.lines)
        for (std::size_t w = 0; w < visual.source.lines[line].words.size(); ++w)
            if (word_is_drawn(visual.source, line, w))
                boxes.push_back(visual.source.lines[line].words[w].box);
    std::sort(boxes.begin(), boxes.end(), [](const auto &a, const auto &b) { return a.x < b.x; });
    for (std::size_t i = 0; i < boxes.size(); ++i)
        for (std::size_t j = i + 1; j < boxes.size() && boxes[j].x < boxes[i].right(); ++j)
            if (boxes[i].y < boxes[j].bottom() && boxes[j].y < boxes[i].bottom())
                return false;
    return true;
}
// True when any drawn word has a glyph font lacks, or that cannot be told. GDI
// would then pick a linked fallback font for it during text output.
inline bool line_needs_link(HDC dc, const SourceLine &line, std::vector<WORD> &glyphs, HFONT base_font = nullptr,
                            const GlyphFontSet *weight_fonts = nullptr)
{
    HFONT active = base_font;
    bool result = false;
    for (const auto &word : line.words)
    {
        if (!word.can_draw())
            continue;
        if (weight_fonts && !weight_fonts->empty())
        {
            const HFONT wf = weight_fonts->select(word.weight_tier);
            if (wf && wf != active)
            {
                SelectObject(dc, wf);
                active = wf;
            }
        }
        glyphs.resize(word.text.size());
        if (GetGlyphIndicesW(dc, word.text.data(), static_cast<int>(word.text.size()), glyphs.data(), GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR ||
            std::find(glyphs.begin(), glyphs.end(), static_cast<WORD>(0xffff)) != glyphs.end())
        {
            result = true;
            break;
        }
    }
    if (base_font && active != base_font)
        SelectObject(dc, base_font);
    return result;
}
struct RasterTotals
{
    unsigned allocations{};
    // Conservative concurrent retained scratch bound; not process/DWM memory.
    std::size_t peak_bytes{};
    unsigned workers{};
    std::size_t workspace_peak_bytes{};
};
struct GlyphProbe
{
    HDC dc{};
    HGDIOBJ previous{};
    explicit GlyphProbe(HFONT font)
    {
        dc = CreateCompatibleDC(nullptr);
        demand(dc != nullptr, "Native glyph probe failed.");
        previous = SelectObject(dc, font);
        if (!previous || previous == HGDI_ERROR)
        {
            DeleteDC(dc);
            dc = nullptr;
            throw std::runtime_error("Native glyph probe font failed.");
        }
    }
    GlyphProbe(const GlyphProbe &) = delete;
    GlyphProbe &operator=(const GlyphProbe &) = delete;
    ~GlyphProbe()
    {
        if (dc)
        {
            SelectObject(dc, previous);
            DeleteDC(dc);
        }
    }
};
// One publication's raster work, staged so the GUI thread may interleave
// independent hidden-window creation between begin_plain_raster and
// finish_plain_raster. Linked-font lines never overlap that window: they
// keep their ordered serial stage inside complete_raster_visuals, after
// the plain job has drained, with no other text work in progress. All
// visuals, source text and the font must stay alive and unchanged until
// complete_raster_visuals returns or throws; it always drains workers.
struct PreparedRaster
{
    bool parallel{};
    RasterJob plain, linked;
    long long began{};
    bool plain_started{}, plain_done{};
    explicit PreparedRaster(std::size_t visuals) : plain(visuals), linked(visuals) { linked.single = true; }
    void revoke() noexcept
    {
        plain.revoked.store(true);
        linked.revoked.store(true);
    }
};
// Partition and clearing only; starts no worker. Throws "Publication
// revoked." when checkpoint withdraws authority before any job begins.
inline void prepare_raster_visuals(PreparedRaster &prepared, const BlockVisuals &visuals, HFONT font,
                                   RasterPool *pool, const std::function<bool()> &checkpoint,
                                   const GlyphFontSet *weight_fonts = nullptr)
{
    LARGE_INTEGER began{};
    QueryPerformanceCounter(&began);
    prepared.began = began.QuadPart;
    prepared.parallel = pool && pool->size() &&
                        std::all_of(visuals.begin(), visuals.end(),
                                    [](const auto &visual) { return drawn_words_disjoint(*visual); });
    if (!prepared.parallel)
        return;
    for (auto *job : {&prepared.plain, &prepared.linked})
    {
        job->font = font;
        job->weight_fonts = weight_fonts;
        job->colors = RasterPalette::current();
    }
    GlyphProbe probe(font);
    std::vector<WORD> glyphs;
    std::size_t order{};
    for (std::size_t slot = 0; slot < visuals.size(); ++slot)
    {
        auto &visual = *visuals[slot];
        visual.colors = prepared.plain.colors;
        visual.clear();
        for (const auto line : visual.block.lines)
        {
            if (checkpoint && !checkpoint())
                throw std::runtime_error("Publication revoked.");
            (OKUREAD_RASTER_LINK_ORDER && line_needs_link(probe.dc, visual.source.lines[line], glyphs, font, weight_fonts) ? prepared.linked : prepared.plain)
                .tasks.push_back({&visual, slot, visual.source_indices[line], order++});
        }
    }
}
inline void begin_plain_raster(PreparedRaster &prepared, RasterPool *pool)
{
    if (prepared.parallel && !prepared.plain.tasks.empty() && !prepared.plain_started)
    {
        pool->begin(prepared.plain);
        prepared.plain_started = true;
    }
}
// Mandatory drain for a begun plain job; a no-op otherwise. After this
// returns or throws, no worker can touch the plain job.
inline void finish_plain_raster(PreparedRaster &prepared, RasterPool *pool, bool pump,
                                const std::function<bool()> &checkpoint)
{
    if (prepared.plain_started)
    {
        prepared.plain_started = false;
        prepared.plain_done = true;
        pool->finish(prepared.plain, pump, checkpoint);
    }
}
// Runs any plain remainder, then the ordered linked stage, failure
// precedence and presentation exactly as the former single call did.
// Throws "Publication revoked." when checkpoint withdraws authority; no
// raster result escapes after that.
inline RasterTotals complete_raster_visuals(PreparedRaster &prepared, const BlockVisuals &visuals, HFONT font,
                                            RasterPool *pool, bool pump, RasterWorkspace &serial,
                                            const std::function<bool()> &checkpoint,
                                            const GlyphFontSet *weight_fonts = nullptr)
{
    if (!prepared.parallel)
    {
        for (const auto &visual : visuals)
            visual->rasterize(font, &serial, checkpoint, weight_fonts);
        return {serial.allocations, serial.peak_bytes, 0, serial.peak_bytes};
    }
    auto &plain = prepared.plain;
    auto &linked = prepared.linked;
    if (prepared.plain_started)
        finish_plain_raster(prepared, pool, pump, checkpoint);
    else if (!prepared.plain_done && !plain.tasks.empty())
    {
        pool->run(plain, pump, checkpoint);
        prepared.plain_done = true;
    }
    // Serial order would never reach a linked line beyond the first failure.
    linked.limit = plain.failure_order;
    if (!plain.revoked.load() && !linked.tasks.empty() && !linked.ended(0))
        pool->run(linked, pump, checkpoint);
    if (plain.revoked.load() || linked.revoked.load() || (checkpoint && !checkpoint()))
        throw std::runtime_error("Publication revoked.");
    if (plain.failure || linked.failure)
    {
        const auto &first = plain.failure_order < linked.failure_order ? plain : linked;
        const auto stage = failure_context.stage;
        failure_context = first.failure_where;
        failure_context.stage = stage;
        std::rethrow_exception(first.failure);
    }
    for (std::size_t i = 0; i < visuals.size(); ++i)
    {
        visuals[i]->ink = plain.ink[i].load() + linked.ink[i].load();
        visuals[i]->paint_covers();
        visuals[i]->present(prepared.began);
    }
    return {plain.allocations.load() + linked.allocations.load(),
            std::max(plain.scratch_upper_bytes.load(), linked.scratch_upper_bytes.load()), pool->size(),
            std::max(plain.peak_bytes.load(), linked.peak_bytes.load())};
}
inline RasterTotals rasterize_visuals(const BlockVisuals &visuals, HFONT font, RasterPool *pool, bool pump,
                                      RasterWorkspace &serial, const std::function<bool()> &checkpoint,
                                      const GlyphFontSet *weight_fonts = nullptr)
{
    PreparedRaster prepared(visuals.size());
    prepare_raster_visuals(prepared, visuals, font, pool, checkpoint, weight_fonts);
    return complete_raster_visuals(prepared, visuals, font, pool, pump, serial, checkpoint, weight_fonts);
}
} // namespace okuread::reading_fixture::native
