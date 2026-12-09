#include "block_visual.hpp"
#include <algorithm>
#include <stdexcept>

namespace okuread::reading_fixture::native
{

RasterPool::RasterPool(unsigned workers, unsigned test_start_limit,
                       const std::function<void(unsigned)> &before_start)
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

RasterPool::~RasterPool() { stop_workers(); }

void RasterPool::begin(RasterJob &job)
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

void RasterPool::finish(RasterJob &job, bool pump, const std::function<bool()> &checkpoint)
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

void RasterPool::run(RasterJob &job, bool pump, const std::function<bool()> &checkpoint)
{
    begin(job);
    finish(job, pump, checkpoint);
}

void RasterPool::stop_workers() noexcept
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

void RasterPool::work()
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

void RasterPool::execute(RasterJob &job) noexcept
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

bool drawn_words_disjoint(const BlockVisual &visual)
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

bool line_needs_link(HDC dc, const SourceLine &line, std::vector<WORD> &glyphs, HFONT base_font,
                     const GlyphFontSet *weight_fonts)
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

GlyphProbe::GlyphProbe(HFONT font)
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

GlyphProbe::~GlyphProbe()
{
    if (dc)
    {
        SelectObject(dc, previous);
        DeleteDC(dc);
    }
}

void prepare_raster_visuals(PreparedRaster &prepared, const BlockVisuals &visuals, HFONT font,
                            RasterPool *pool, const std::function<bool()> &checkpoint,
                            const GlyphFontSet *weight_fonts)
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

void begin_plain_raster(PreparedRaster &prepared, RasterPool *pool)
{
    if (prepared.parallel && !prepared.plain.tasks.empty() && !prepared.plain_started)
    {
        pool->begin(prepared.plain);
        prepared.plain_started = true;
    }
}

void finish_plain_raster(PreparedRaster &prepared, RasterPool *pool, bool pump,
                         const std::function<bool()> &checkpoint)
{
    if (prepared.plain_started)
    {
        prepared.plain_started = false;
        prepared.plain_done = true;
        pool->finish(prepared.plain, pump, checkpoint);
    }
}

RasterTotals complete_raster_visuals(PreparedRaster &prepared, const BlockVisuals &visuals, HFONT font,
                                     RasterPool *pool, bool pump, RasterWorkspace &serial,
                                     const std::function<bool()> &checkpoint,
                                     const GlyphFontSet *weight_fonts)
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

RasterTotals rasterize_visuals(const BlockVisuals &visuals, HFONT font, RasterPool *pool, bool pump,
                               RasterWorkspace &serial, const std::function<bool()> &checkpoint,
                               const GlyphFontSet *weight_fonts)
{
    PreparedRaster prepared(visuals.size());
    prepare_raster_visuals(prepared, visuals, font, pool, checkpoint, weight_fonts);
    return complete_raster_visuals(prepared, visuals, font, pool, pump, serial, checkpoint, weight_fonts);
}

} // namespace okuread::reading_fixture::native
