// Headless checks of toolbar policy. No window, capture, GPU or file access.
#include "auto_refresh.hpp"
#include "toolbar_layout.hpp"
#include "toolbar_theme.hpp"
#include "native_workflow.hpp"
#include "tray_status.hpp"
#include "protocol.hpp"
#include <cstdio>
#include <cstdlib>
#include <numeric>

using namespace okuread::prototype;
using namespace okuread::native_ui;
using namespace std::chrono_literals;

namespace
{
int checks{};
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #condition);                                        \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

const auto t0 = AutoRefreshPolicy::Time{} + 1h;

void auto_starts_off_and_needs_enable()
{
    AutoRefreshPolicy p;
    CHECK(!p.enabled() && !p.armed() && !p.take(t0 + 1h));
    (void)p.request_finished(t0, true);
    CHECK(!p.armed()); // A manual read never arms it.
}
void one_shot_schedules_after_completion()
{
    AutoRefreshPolicy p;
    p.interval(3000ms, t0);
    p.enable(t0);
    CHECK(!p.take(t0 + 2999ms));
    CHECK(p.take(t0 + 3000ms));
    CHECK(!p.armed());
    CHECK(!p.take(t0 + 1h)); // Consumed; nothing is due until the request ends.
    p.request_started(t0 + 3000ms);
    CHECK(!p.take(t0 + 2h)); // Never while busy.
    const auto done = t0 + 2h + 5s;
    CHECK(!p.request_finished(done, true));
    CHECK(p.delay(done) == 3000ms); // Counted from completion, not from the tick.
}
void long_read_builds_no_backlog()
{
    AutoRefreshPolicy p;
    p.interval(1000ms, t0);
    p.enable(t0);
    unsigned requests{};
    auto now = t0;
    const auto end = t0 + 1000s;
    while (now < end)
    {
        now += 100ms; // A timer may be late or frequent; it cannot create work.
        if (p.take(now))
        {
            ++requests;
            p.request_started(now);
            CHECK(!p.take(now));
            now += 9000ms; // Each read outlasts nine intervals.
            (void)p.request_finished(now, true);
        }
    }
    CHECK(requests == 100); // Read, then one interval; no catch-up reads.
    now += 1h;
    CHECK(p.take(now));
    CHECK(!p.take(now)); // A long stall still owes exactly one read.
}
void pause_waits_a_full_interval()
{
    AutoRefreshPolicy p;
    p.interval(3000ms, t0);
    p.enable(t0);
    p.pause(AutoRefreshPolicy::Pause::settings, true, t0 + 1s);
    CHECK(p.paused() && !p.take(t0 + 1h));
    p.pause(AutoRefreshPolicy::Pause::document, true, t0 + 2h);
    p.pause(AutoRefreshPolicy::Pause::settings, false, t0 + 3h);
    CHECK(p.paused() && !p.armed()); // The other reason still holds.
    p.pause(AutoRefreshPolicy::Pause::document, false, t0 + 4h);
    CHECK(!p.paused() && !p.take(t0 + 4h + 2999ms) && p.take(t0 + 4h + 3000ms));
}
void pause_during_read_stays_disarmed()
{
    AutoRefreshPolicy p;
    p.enable(t0);
    p.request_started(t0);
    p.pause(AutoRefreshPolicy::Pause::document, true, t0 + 1s);
    CHECK(!p.request_finished(t0 + 2s, true));
    CHECK(!p.armed());
    p.pause(AutoRefreshPolicy::Pause::document, false, t0 + 3s);
    CHECK(p.delay(t0 + 3s) == 3000ms);
}
void user_pause_survives_settings_and_auto_changes()
{
    AutoRefreshPolicy p;
    p.enable(t0);
    p.pause(AutoRefreshPolicy::Pause::user,true,t0);
    p.pause(AutoRefreshPolicy::Pause::settings,true,t0);
    p.pause(AutoRefreshPolicy::Pause::settings,false,t0+1s);
    CHECK(p.enabled() && p.paused() && !p.take(t0+1h));
    p.disable();p.enable(t0+2h);
    CHECK(!p.armed());
    p.pause(AutoRefreshPolicy::Pause::user,false,t0+3h);
    CHECK(p.delay(t0+3h)==3000ms);
    p.pause(AutoRefreshPolicy::Pause::user,true,t0+3h+1s);
    p.disable();
    p.pause(AutoRefreshPolicy::Pause::user,false,t0+4h);
    CHECK(!p.enabled() && !p.armed());
}
void failure_and_close_disarm_without_rearm()
{
    AutoRefreshPolicy p;
    p.enable(t0);
    p.request_started(t0);
    CHECK(p.request_finished(t0 + 1s, false));
    CHECK(!p.enabled() && !p.armed() && !p.take(t0 + 1h));
    p.pause(AutoRefreshPolicy::Pause::settings, true, t0 + 2h);
    p.pause(AutoRefreshPolicy::Pause::settings, false, t0 + 3h);
    CHECK(!p.armed()); // Resuming never rearms a stopped schedule.
    p.skipped(t0 + 4h);
    CHECK(!p.armed());
    p.enable(t0 + 5h);
    p.disable();
    CHECK(!p.request_finished(t0 + 6h, true) && !p.armed()); // A late result after Close.
    p.request_abandoned();
    CHECK(!p.enabled());
}
void changed_interval_applies_from_change()
{
    AutoRefreshPolicy p;
    p.enable(t0);
    p.interval(10000ms, t0 + 2s);
    CHECK(p.delay(t0 + 2s) == 10000ms);
    p.interval(-1ms, t0 + 3s); // Invalid; zero is now the fastest choice.
    CHECK(p.delay(t0 + 3s) == 9000ms);
}
void fps_counts_read_time_without_a_backlog()
{
    for (const auto period : {67ms, 200ms, 500ms})
    {
        AutoRefreshPolicy p;
        p.interval(period,t0);p.enable(t0);
        CHECK(!p.take(t0 + period - 1ms));
        auto began=t0 + period;
        CHECK(p.take(began));p.request_started(began);
        CHECK(!p.armed() && !p.take(began + 1h));
        const auto done=began + 20ms;
        CHECK(!p.request_finished(done,true));
        CHECK(p.delay(done)==period-20ms);
        CHECK(!p.take(began+period-1ms) && p.take(began+period));
        began+=period;p.request_started(began);
        const auto slow=began+10s;
        CHECK(!p.request_finished(slow,true) && p.delay(slow)==0ms);
        CHECK(p.take(slow) && !p.take(slow)); // One read, never catch-up work.
        p.request_started(slow);
        CHECK(!p.take(slow+1h));
        CHECK(!p.request_finished(slow+20ms,true));
        CHECK(p.delay(slow+20ms)==period-20ms); // Rebased to this read's start.
    }
}
void fastest_refresh_obeys_pause_failure_and_close()
{
    AutoRefreshPolicy p;
    p.interval(0ms,t0);p.enable(t0);
    CHECK(p.delay(t0)==0ms && p.take(t0) && !p.take(t0));
    p.request_started(t0);
    CHECK(!p.take(t0+1h));
    CHECK(!p.request_finished(t0+250ms,true));
    CHECK(p.delay(t0+250ms)==0ms);
    p.pause(AutoRefreshPolicy::Pause::user,true,t0+250ms);
    p.pause(AutoRefreshPolicy::Pause::settings,true,t0+250ms);
    p.pause(AutoRefreshPolicy::Pause::settings,false,t0+1s);
    CHECK(p.enabled() && !p.armed() && !p.take(t0+2s));
    p.pause(AutoRefreshPolicy::Pause::user,false,t0+3s);
    CHECK(p.take(t0+3s));p.request_started(t0+3s);
    CHECK(p.request_finished(t0+4s,false));
    CHECK(!p.enabled() && !p.take(t0+5s));
    p.enable(t0+6s);CHECK(p.take(t0+6s));p.request_started(t0+6s);
    p.disable();p.request_abandoned();
    CHECK(!p.request_finished(t0+7s,true) && !p.armed());
    p.enable(t0+8s);p.interval(200ms,t0+8s);
    CHECK(!p.take(t0+8s+199ms) && p.take(t0+8s+200ms));
}
void speech_policy()
{
    CHECK(speak_status(false, false) && speak_status(false, true));
    CHECK(speak_status(true, true));
    CHECK(!speak_status(true, false)); // Routine ticks are silent.
}
void settings_defaults_and_bounds()
{
    const UiSettings defaults;
    CHECK(defaults.interval_ms == 3000 && defaults.gpu_ms == 60000 && defaults.memory_ms == 900000);
    CHECK(defaults.appearance == Appearance::system);
    CHECK(defaults.retention() == ModelRetention{});
    for (const auto gpu : gpu_choices)
        for (const auto memory : memory_choices)
        {
            UiSettings value;
            value.gpu_ms = gpu.milliseconds;
            value.memory_ms = memory.milliseconds;
            const auto result = normalize(value);
            result.value.retention().validate(); // Every reachable pair satisfies the broker contract.
            CHECK(result.value.memory_ms >= result.value.gpu_ms);
            CHECK(result.memory_raised == (memory.milliseconds < gpu.milliseconds));
            CHECK(result.value.gpu_ms == gpu.milliseconds);
        }
}
void settings_round_trip_and_corruption()
{
    UiSettings value;
    value.interval_ms = 10000;
    value.appearance = Appearance::dark;
    value.gpu_ms = 300000;
    value.memory_ms = 3600000;
    CHECK(value.extra_models);
    auto disabled=value;disabled.extra_models=false;CHECK(parse_settings(serialize(disabled))==disabled);
    const auto legacy="okuread-ui-settings-v1\ninterval_ms=3000\nappearance=system\ngpu_ms=60000\nmemory_ms=900000\n";CHECK(parse_settings(legacy) && parse_settings(legacy)->extra_models);
    CHECK(!parse_settings(std::string(legacy)+"extra_models=2\n"));
    // Decision 0026: "Cover original letters" is off by default, is written only
    // when on, and follows extra_models in the file.
    CHECK(!value.cover_letters && serialize(value).find("cover_letters")==std::string::npos);
    CHECK(parse_settings(legacy) && !parse_settings(legacy)->cover_letters);
    auto covering=value;covering.cover_letters=true;
    CHECK(serialize(covering).ends_with("extra_models=1\ncover_letters=1\n") && parse_settings(serialize(covering))==covering);
    CHECK(serialize(covering).size()<=maximum_settings_bytes);
    CHECK(parse_settings(std::string(legacy)+"extra_models=0\ncover_letters=0\n") && !parse_settings(std::string(legacy)+"extra_models=0\ncover_letters=0\n")->cover_letters);
    CHECK(!parse_settings(std::string(legacy)+"extra_models=1\ncover_letters=2\n"));
    CHECK(!parse_settings(std::string(legacy)+"cover_letters=1\n"));
    CHECK(!parse_settings(std::string(legacy)+"extra_models=1\ncover_letters=1\ncover_letters=1\n"));
    const auto text = serialize(value);
    CHECK(parse_settings(text) == value);
    CHECK(text.size() <= maximum_settings_bytes);
    CHECK(text.find("text=") == text.npos); // Only preference keys exist.
    for (const auto choice : interval_choices)
    {
        auto preference=value;preference.interval_ms=choice.milliseconds;
        CHECK(parse_settings(serialize(preference))==preference);
    }
    const auto replaced = [&](std::string_view from, std::string_view to) {
        auto copy = text;
        copy.replace(copy.find(from), from.size(), to);
        return copy;
    };
    for (const auto &bad : {std::string{}, std::string("garbage"), text.substr(0, text.size() - 1), text + "x",
                            text + "interval_ms=3000\n", std::string(4096, 'a'), replaced("interval_ms=10000", "interval_ms=4000"),
                            replaced("interval_ms=10000", "interval_ms=-1"), replaced("interval_ms=10000", "interval_ms=1e4"),
                            replaced("appearance=dark", "appearance=blue"), replaced("gpu_ms=300000", "gpu_ms=0"),
                            replaced("memory_ms=3600000", "memory_ms=60000"), // Below GPU.
                            replaced("memory_ms=3600000", "memory_ms=99999999999999999999"),
                            replaced("okuread-ui-settings-v1", "okuread-ui-settings-v2")})
        CHECK(!parse_settings(bad));
}
void palettes_meet_contrast()
{
    for (const auto &p : {dark_palette, light_palette})
    {
        CHECK(contrast_ratio(p.text, p.window) >= 4.5);
        CHECK(contrast_ratio(p.control_text, p.control) >= 4.5);
        CHECK(contrast_ratio(p.control_text, p.hot) >= 4.5);
        CHECK(contrast_ratio(p.muted, p.control) >= 4.5);
        CHECK(contrast_ratio(p.muted, p.window) >= 4.5); // Model state text.
        CHECK(contrast_ratio(p.disabled, p.control) >= 4.5);
        CHECK(contrast_ratio(p.on_accent, p.accent) >= 4.5);
        CHECK(contrast_ratio(p.focus, p.window) >= 3.0);
        CHECK(contrast_ratio(p.focus, p.control) >= 3.0);
        CHECK(contrast_ratio(p.border, p.window) >= 3.0);
        CHECK(contrast_ratio(p.accent, p.control) >= 3.0);
        CHECK(contrast_ratio(p.control_text, p.selected) >= 4.5);
        CHECK(contrast_ratio(p.focus, p.selected) >= 3.0);
        CHECK(contrast_ratio(p.accent, p.window) >= 3.0);
        CHECK(contrast_ratio(p.accent, p.selected) >= 3.0);
    }
    CHECK(contrast_ratio({0, 0, 0}, {255, 255, 255}) > 20.9);
}
void high_contrast_always_wins()
{
    const ContrastColors system{{0, 0, 0}, {255, 255, 0}, {1, 1, 1}, {0, 255, 0}, {0, 255, 255}, {0, 0, 1}, {9, 200, 9}};
    for (const auto choice : {Appearance::system, Appearance::light, Appearance::dark})
        for (const auto light : {false, true})
        {
            const auto p = resolve_palette(choice, light, system);
            CHECK(p.high_contrast && p.window == system.window && p.text == system.window_text);
            CHECK(p.control == system.button && p.control_text == system.button_text);
            CHECK(p.accent == system.highlight && p.on_accent == system.highlight_text && p.disabled == system.gray_text);
        }
    CHECK(resolve_palette(Appearance::system, true, {}) == light_palette);
    CHECK(resolve_palette(Appearance::system, false, {}) == dark_palette);
    CHECK(resolve_palette(Appearance::dark, true, {}) == dark_palette);
    CHECK(resolve_palette(Appearance::light, false, {}) == light_palette);
}
// Widths in proportion to Segoe UI at 16 point, scaled like text.
ToolbarInput sized(int percent, int available, int line_wrap_height = 0)
{
    ToolbarInput in;
    const auto scaled = [&](int value) { return value * percent / 100; };
    const auto line = scaled(28), row = std::max(44, scaled(40));
    in.commands.widths = {scaled(170), scaled(190), scaled(135), scaled(170)};
    in.switches.widths = {scaled(225), scaled(235), scaled(205)};
    const auto height = [=](const std::vector<int> &natural) {
        return [=](std::size_t i, int width) {
            return natural[i] <= width ? row : row + line + line_wrap_height;
        };
    };
    in.commands.height = height(in.commands.widths);
    in.switches.height = height(in.switches.widths);
    in.status_width = scaled(200);
    in.models_width = scaled(170);
    in.status_height = [=](int) { return line; };
    in.models_height = [=](int) { return line; };
    in.available_width = available;
    in.padding = 10;
    in.gap = 6;
    return in;
}
void assert_sound(const ToolbarLayout &out, int available)
{
    CHECK(out.width <= available);
    const LayoutRect area{0, 0, out.width, out.height};
    std::vector<LayoutRect> all{out.status, out.models};
    all.insert(all.end(), out.commands.begin(), out.commands.end());
    all.insert(all.end(), out.switches.begin(), out.switches.end());
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        CHECK(all[i].width > 0 && all[i].height > 0 && area.contains(all[i]));
        for (std::size_t j = i + 1; j < all.size(); ++j)
            CHECK(!all[i].overlaps(all[j]));
    }
    // Keyboard order stays the reading order after every reflow.
    for (const auto *list : {&out.commands, &out.switches})
        for (std::size_t i = 1; i < list->size(); ++i)
            CHECK((*list)[i].y > (*list)[i - 1].y || (*list)[i].x > (*list)[i - 1].x);
    CHECK(out.commands.back().bottom() <= out.switches.front().y);
}
void toolbar_reflows()
{
    for (const auto percent : {100, 125, 150, 175, 200, 225})
        for (const auto available : {320, 480, 640, 768, 1024, 1080, 1280, 1920, 2560, 3840, 7680})
            assert_sound(toolbar_layout(sized(percent, available)), available);
    const auto compact = toolbar_layout(sized(100, 1920));
    CHECK(compact.commands[3].y == compact.commands[0].y); // Two control rows at 100 percent.
    CHECK(compact.switches[2].y == compact.switches[0].y);
    CHECK(compact.width < 800); // Wide monitors never stretch the strip.
    const auto narrow = toolbar_layout(sized(225, 1080));
    CHECK(narrow.commands[1].y == narrow.commands[0].y && narrow.commands[2].y > narrow.commands[0].y);
    CHECK(narrow.commands[3].y == narrow.commands[2].y); // Even rows, no orphan.
    CHECK(narrow.switches[1].y > narrow.switches[0].y);  // Three do not fit; no 2+1 orphan.
    const auto phone = toolbar_layout(sized(225, 480));
    for (std::size_t i = 1; i < phone.commands.size(); ++i)
        CHECK(phone.commands[i].y > phone.commands[i - 1].y);
    CHECK(phone.models.y > phone.status.y); // Status and model state stack.
    bool threw{};
    try
    {
        (void)toolbar_layout(sized(100, 20));
    }
    catch (const std::runtime_error &)
    {
        threw = true;
    }
    CHECK(threw);
    CHECK(row_capacity({10, 10, 10, 10}, 34, 2) == 2);
    CHECK(row_capacity({10, 10, 10}, 22, 2) == 1);
    CHECK(row_capacity({10, 10, 10}, 34, 2) == 3);
}
void selected_strip_reflows()
{
    for (const auto percent : {100, 125, 150, 175, 200, 225})
        for (const auto available : {320, 390, 480, 640, 768, 1024, 1280, 1920, 3840, 7680})
        {
            StripInput in;
            const auto scale = [=](int n) { return n * percent / 100; };
            in.tiles.widths = {scale(100), scale(100), scale(90), scale(140), scale(90), scale(45)};
            in.tiles.height = [=](std::size_t i, int width) {
                return std::max(34,scale(30)) + (width < scale(60) && i!=5 ? scale(20) : 0);
            };
            in.brand_width = scale(110); in.brand_height = scale(28); in.close_size = std::max(44, scale(32));
            in.close_floor = 28;
            in.status_width = scale(220);
            in.status_row_height = scale(28);
            in.status_height = [=](int width) { return width < scale(180) ? scale(56) : scale(28); };
            in.available_width = available; in.padding = 16; in.gap = 8;
            const auto out = strip_layout(in);
            CHECK(out.width <= available);
            // The name is never cut ("OkuRea") while the strip is at least as wide
            // as the name, and the header buttons never go below their floor.
            const int content = out.width - 2 * in.padding;
            if (content >= in.brand_width) CHECK(out.brand.width == in.brand_width);
            CHECK(out.minimize.width == out.commands[2].width);
            CHECK(out.minimize.width >= std::min({in.close_floor, in.close_size, (content - in.gap) / 2}));
            CHECK(out.minimize.width <= in.close_size);
            CHECK(out.brand_alone == (out.minimize.y >= out.brand.bottom()));
            const LayoutRect area{0,0,out.width,out.height};
            std::vector<LayoutRect> all{out.brand,out.status,out.pause,out.minimize};
            all.insert(all.end(),out.commands.begin(),out.commands.end());
            all.insert(all.end(),out.switches.begin(),out.switches.end());
            for (std::size_t i=0;i<all.size();++i)
            {
                CHECK(all[i].width>0 && all[i].height>0 && area.contains(all[i]));
                for (std::size_t j=i+1;j<all.size();++j) CHECK(!all[i].overlaps(all[j]));
            }
            const std::vector<LayoutRect> row{out.pause,out.commands[0],out.switches[0],out.switches[1],out.switches[2],out.commands[1]};
            for (std::size_t i=1;i<row.size();++i)
                CHECK(row[i].y>row[i-1].y || (row[i].y==row[i-1].y && row[i].x>row[i-1].x));
            CHECK(out.commands[2].bottom()<=row[0].y);
            if (percent==100 && available==1920)
            {
                CHECK(row.front().y==row.back().y);
                CHECK(out.width<900);
                CHECK(out.brand.y==out.status.y);
                in.status_height = [=](int) { return scale(84); };
                CHECK(strip_layout(in).status.y > out.brand.y);
                in.status_row_height = StripInput{}.status_row_height;
                CHECK(strip_layout(in).status.y == out.brand.y);
            }
        }
}
// The shape of the case seen in round 3 (225 % text in a 390-px work area): the
// name needs slightly more than two full-size header buttons leave. The sizes
// here are chosen for the test, not measured from the app.
void brand_is_never_cut()
{
    const auto strip = [](int available, int floor) {
        StripInput in;
        in.tiles.widths = {190, 180, 170, 300, 240, 80};
        in.tiles.height = [](std::size_t, int) { return 77; };
        in.brand_width = 206; in.brand_height = 66; in.close_size = 72; in.close_floor = floor;
        in.status_width = 400;
        in.status_row_height = 66;
        in.status_height = [](int width) { return width < 400 ? 132 : 66; };
        in.available_width = available; in.padding = 15; in.gap = 6;
        return strip_layout(in);
    };
    const auto before = strip(390, 0); // No floor given: the buttons keep their size.
    CHECK(before.brand.width == 206 && before.brand_alone && before.minimize.width == 72);
    const auto narrow = strip(390, 42);
    // The two buttons give up one pixel each and the name stays whole, on the same row.
    CHECK(narrow.brand.width == 206 && !narrow.brand_alone);
    CHECK(narrow.minimize.width == 71 && narrow.commands[2].width == 71);
    CHECK(narrow.minimize.y == narrow.brand.y + (narrow.brand.height - 71) / 2);
    CHECK(narrow.minimize.x >= narrow.brand.right() + 6 && narrow.commands[2].right() == 390 - 15);
    // Narrower still: at the floor the name no longer fits beside the buttons,
    // so it takes the first row and the buttons the next. Nothing overlaps.
    const auto tight = strip(320, 42);
    CHECK(tight.brand.width == 206 && tight.brand_alone && tight.minimize.width == 42);
    CHECK(tight.minimize.y >= tight.brand.bottom() && tight.status.y >= tight.minimize.bottom());
    CHECK(tight.pause.y >= tight.status.bottom());
    // Narrower than the name itself: only then is it clipped, to the strip.
    const auto tiny = strip(200, 42);
    CHECK(tiny.brand.width == 200 - 2 * 15 && tiny.brand_alone);
    // With room to spare nothing changes: full-size buttons beside the name.
    const auto wide = strip(1920, 42);
    CHECK(wide.brand.width == 206 && !wide.brand_alone && wide.minimize.width == 72 && wide.minimize.y == wide.brand.y);
}
void flyout_stays_in_work_area()
{
    const LayoutRect anchor{500, 80, 100, 44};
    for (const LayoutRect work : {LayoutRect{0, 0, 1920, 1040}, LayoutRect{-1920, -300, 1920, 1040},
                                  LayoutRect{-1080, 0, 1080, 1880}, LayoutRect{3840, 200, 640, 900}})
    {
        const LayoutRect bar{work.x + 40, work.y + 40, std::min(700, work.width - 80), 180};
        const LayoutRect button{bar.right() - 100, bar.y + 60, 100, 44};
        const auto below = place_flyout(bar, button, 500, 500, work, 8);
        CHECK(work.contains(below.bounds) && !below.bounds.overlaps(bar) && !below.scrolls);
        CHECK(below.bounds.y == bar.bottom() + 8);
        const LayoutRect low{bar.x, work.bottom() - 200, bar.width, 180};
        const auto above = place_flyout(low, button, 500, 500, work, 8);
        CHECK(work.contains(above.bounds) && !above.bounds.overlaps(low) && above.bounds.bottom() == low.y - 8);
        const auto tall = place_flyout(bar, button, 500, 5000, work, 8);
        CHECK(work.contains(tall.bounds) && tall.scrolls && tall.bounds.height == work.height);
        const auto wide = place_flyout(bar, button, 9000, 300, work, 8);
        CHECK(work.contains(wide.bounds) && wide.bounds.width == work.width);
    }
    const auto beside = place_flyout({0, 300, 700, 400}, anchor, 500, 800, {0, 0, 1920, 1040}, 8);
    CHECK(beside.bounds.x == 708 && !beside.covers_toolbar);
    const auto covering = place_flyout({0, 300, 1800, 400}, anchor, 500, 800, {0, 0, 1920, 1040}, 8);
    CHECK(covering.covers_toolbar);
}
void brief_status_is_short_and_keeps_the_details()
{
    NativeWorkflow flow;
    CHECK(flow.brief() == L"Press Refresh to read the screen"); // First run: the next step, not a state name.
    const auto started = flow.dispatch(WorkflowCommand::refresh);
    CHECK(flow.brief() == L"Reading the screen");
    (void)flow.completed(*started.start, L"one two", 2, 1);
    CHECK(flow.brief() == L"Ready · 2 words");
    CHECK(flow.brief().find(L"one") == std::wstring::npos); // Counts, never recognized text.
    const auto second = flow.dispatch(WorkflowCommand::refresh);
    (void)flow.failed(*second.start, WorkflowFailure::capture_exclusion);
    CHECK(flow.brief() == L"Not read: OkuRead could not hide its own windows · earlier text kept · Refresh to try again");
    const auto third = flow.dispatch(WorkflowCommand::refresh);
    (void)flow.completed(*third.start, L"one", 1, 1);
    CHECK(flow.brief() == L"Ready · 1 word");
    (void)flow.overlay_unavailable(flow.snapshot()->token);
    CHECK(flow.brief().find(L"Read document") != std::wstring::npos);
    (void)flow.dispatch(WorkflowCommand::close_overlay);
    CHECK(flow.brief() == L"Overlay off · Refresh to read");
    (void)flow.invalidate(WorkflowInvalidation::session_unavailable);
    CHECK(flow.brief() == L"Session locked");
}
void tray_repeats_the_state()
{
    using okuread::native_app::tray_status;
    using okuread::native_app::tray_tip;
    NativeWorkflow flow;
    CHECK(tray_status(flow, false) == flow.brief());
    CHECK(tray_status(flow, true) == flow.brief()); // Auto is a preference until the overlay is on.
    const auto started = flow.dispatch(WorkflowCommand::refresh);
    CHECK(tray_status(flow, false) == L"Reading the screen");
    CHECK(tray_status(flow, true) == L"Auto refresh on");
    CHECK(tray_status(flow, false, true) == L"One-time setup");
    CHECK(tray_status(flow, true, true) == L"One-time setup");
    (void)flow.completed(*started.start, L"one two", 2, 1);
    CHECK(tray_status(flow, false) == L"Ready · 2 words");
    CHECK(tray_status(flow, true) == L"Auto refresh on"); // The same line from read to read.
    CHECK(tray_status(flow, false, true) == L"Ready · 2 words"); // Only busy state reports setup.
    const auto second = flow.dispatch(WorkflowCommand::refresh);
    (void)flow.failed(*second.start, WorkflowFailure::ocr_worker);
    CHECK(tray_status(flow, true) == flow.brief()); // A problem is never hidden behind Auto.
    CHECK(tray_tip(L"Paused", true, true) == L"OkuRead — Paused\nCtrl+Alt+G turns the overlay off");
    CHECK(tray_tip(L"Paused", false, true) == L"OkuRead — Paused\nCtrl+Alt+G turns the overlay on");
    CHECK(tray_tip(L"Paused", true, false) == L"OkuRead — Paused\nSelect to show the controls"); // No shortcut that Windows refused.
    CHECK(tray_tip(L"Paused", true, true, true, true) == L"OkuRead — Paused\nCtrl+Alt+Shift+P resumes");
    CHECK(tray_tip(L"Paused", true, true, true, false) == L"OkuRead — Paused\nCtrl+Alt+G turns the overlay off");
    CHECK(tray_tip(std::wstring(300, L'x'), true, true).size() == 127);
    for (unsigned i = 0; i < workflow_failure_count; ++i)
        for (const bool kept : {false, true})
        {
            const auto line = failure_line(static_cast<WorkflowFailure>(i), kept);
            const auto status = L"OkuRead — " + line;
            for (const bool shortcut : {false, true})
            {
                const auto tip = tray_tip(line, true, shortcut);
                const auto hint = shortcut ? L"\nCtrl+Alt+G turns the overlay off" : L"\nSelect to show the controls";
                const auto full = status + hint;
                CHECK(status.size() <= 127);
                CHECK(tip == (full.size() <= 127 ? full : status));
            }
        }
    CHECK(okuread::native_app::tray_menu_status(L"A & B") == L"A && B");
}
void stable_labels()
{
    namespace l = workflow_labels;
    for (const auto *label : {&l::auto_refresh, &l::click_through, &l::show_text, &l::settings})
    {
        const std::wstring_view name(label->name);
        CHECK(!name.ends_with(L"On") && !name.ends_with(L"Off")); // State belongs to TogglePattern.
        std::wstring plain(label->text);
        std::erase(plain, L'&');
        CHECK(plain == name);
    }
}
void preparation_checkpoints_and_wire_bounds()
{
    for(unsigned components:{2U,4U,64U})for(unsigned component=1;component<=components;++component)
        for(const auto phase:{PreparationPhase::optimizing,PreparationPhase::validating,PreparationPhase::saving,PreparationPhase::ready}){
            const PreparationProgress p{phase,component,components};p.validate();
            CHECK(p.completed()==component-1+(phase==PreparationPhase::ready));
            CHECK(p.finished()==(phase==PreparationPhase::ready && component==components));
            // One count on the card: the step line names the step; "X of N steps complete"
            // sits under the bar (UI council round 2). No internal model names.
            CHECK(p.description().find(L" of "+std::to_wstring(components))==std::wstring::npos);
            CHECK(p.description().find(L"Tiny")==std::wstring::npos && p.description().find(L"Medium")==std::wstring::npos);
            CHECK(p.description().find(L'%')==std::wstring::npos);
            const auto wire=ipc::encode_preparation({7,9},p);ipc::Reader r{wire.bytes};
            CHECK(r.token()==(okuread::RequestToken{7,9}));const auto decoded=ipc::decode_preparation(r);
            CHECK(decoded.phase==phase && decoded.component==component && decoded.components==components);
        }
    const PreparationProgress optional_done{PreparationPhase::ready,3,4};
    CHECK(optional_done.description()==L"Finished setup step for optional fast text detection");
    const PreparationProgress required_done{PreparationPhase::ready,2,4};
    CHECK(required_done.description()==L"Ready: text recognition");
    for(const PreparationProgress bad:std::array<PreparationProgress,6>{{{PreparationPhase{},1,2},
        {static_cast<PreparationPhase>(5),1,2},{PreparationPhase::optimizing,0,2},
        {PreparationPhase::optimizing,3,2},{PreparationPhase::optimizing,1,3},{PreparationPhase::optimizing,1,66}}}){
        bool refused{};try{(void)ipc::encode_preparation({1,1},bad);}catch(const std::runtime_error&){refused=true;}CHECK(refused);
    }
    auto wire=ipc::encode_preparation({1,1},{PreparationPhase::optimizing,1,2});
    wire.value(0U);ipc::Reader reader{wire.bytes};(void)reader.token();
    bool refused{};try{(void)ipc::decode_preparation(reader);}catch(const std::runtime_error&){refused=true;}CHECK(refused);
    PreparationSequence sequence;
    sequence.accept({PreparationPhase::optimizing,2,4}); // Cached first component.
    sequence.accept({PreparationPhase::validating,2,4});sequence.accept({PreparationPhase::saving,2,4});sequence.accept({PreparationPhase::ready,2,4});
    sequence.accept({PreparationPhase::ready,3,4}); // Cached engine on the next GPU.
    sequence.accept({PreparationPhase::optimizing,4,4});sequence.accept({PreparationPhase::ready,4,4});
    refused=false;try{sequence.accept({PreparationPhase::ready,4,4});}catch(const std::runtime_error&){refused=true;}CHECK(refused);
    for(const auto bad:std::array<PreparationProgress,4>{{{PreparationPhase::optimizing,1,4},{PreparationPhase::ready,3,4},
        {PreparationPhase::saving,2,6},{PreparationPhase::optimizing,2,4}}}){
        PreparationSequence active;active.accept({PreparationPhase::optimizing,2,4});active.accept({PreparationPhase::saving,2,4});
        refused=false;try{active.accept(bad);}catch(const std::runtime_error&){refused=true;}CHECK(refused);
    }
}
// UI council rounds 5 and 6: the setup card shows the measured time since it
// opened on its own row, in whole words, and never a zero.
void setup_shows_the_time_so_far()
{
    for (std::uint64_t seconds = 0; seconds < setup_time_quiet_seconds; ++seconds)
        CHECK(setup_time_text(seconds).empty());
    CHECK(setup_time_text(5) == L"5 seconds so far" && setup_time_text(59) == L"59 seconds so far");
    CHECK(setup_time_text(60) == L"1 minute so far" && setup_time_text(61) == L"1 minute 1 second so far");
    CHECK(setup_time_text(65) == L"1 minute 5 seconds so far" && setup_time_text(120) == L"2 minutes so far");
    CHECK(setup_time_text(1200) == L"20 minutes so far"); // The setup watchdog's limit.
    CHECK(setup_time_longest() == L"59 minutes 59 seconds so far");
    for (std::uint64_t seconds = 0; seconds <= 3600; ++seconds)
    {
        const auto text = setup_time_text(seconds);
        // Nothing is longer than the room the card keeps for the row.
        CHECK(text.size() <= setup_time_longest().size());
        if (text.empty())
            continue;
        // No zero part, no abbreviation a screen reader spells out, no
        // percentage, no countdown, no promise about what is left.
        CHECK(text.ends_with(L" so far") && !text.starts_with(L"0 ") && text.find(L" 0 ") == std::wstring::npos);
        for (const auto banned : {L"%", L" s ", L" min ", L"left", L"remaining", L"about", L"working"})
            CHECK(text.find(banned) == std::wstring::npos);
    }
}
// UI council round 6: Settings lists every shortcut in one place. Round 10: in
// the tray menu's order, with Read document's own keys under it.
void settings_lists_every_shortcut()
{
    CHECK(shortcut_rows.size() == shortcut_count && shortcut_count == 9);
    // Top to bottom as the tray menu shows them; Read document is last because
    // the menu has it under Advanced.
    CHECK(shortcut_line(0, all_shortcuts_mask) == L"Turn overlay on or off: Ctrl+Alt+G");
    CHECK(shortcut_line(1, all_shortcuts_mask) == L"Refresh: Ctrl+Alt+Shift+R");
    CHECK(shortcut_line(2, all_shortcuts_mask) == L"Show controls: Ctrl+Alt+O");
    CHECK(shortcut_line(3, all_shortcuts_mask) == L"Pause or resume: Ctrl+Alt+Shift+P");
    CHECK(shortcut_line(4, all_shortcuts_mask) == L"Auto refresh: Ctrl+Alt+Shift+A");
    CHECK(shortcut_line(5, all_shortcuts_mask) == L"Click through: Ctrl+Alt+Shift+C");
    CHECK(shortcut_line(6, all_shortcuts_mask) == L"Show text: Ctrl+Alt+Shift+T");
    CHECK(shortcut_line(7, all_shortcuts_mask) == L"Settings: Ctrl+Alt+Shift+S");
    CHECK(shortcut_line(8, all_shortcuts_mask) == L"Read document: Ctrl+Alt+T");
    // Every registered shortcut has exactly one row, with the chord Windows registers.
    unsigned seen{};
    for (unsigned row = 0; row < shortcut_count; ++row)
    {
        const auto bit = shortcut_rows[row].bit;
        CHECK(bit < shortcut_count && !(seen & (1U << bit)));
        seen |= 1U << bit;
        const auto chord = bit < workflow_shortcuts.size() ? workflow_shortcuts[bit].chord
                                                           : toolbar_shortcuts[bit - workflow_shortcuts.size()].chord;
        CHECK(shortcut_line(row, all_shortcuts_mask) == std::wstring(shortcut_rows[row].action) + L": " + chord);
        // A refused shortcut keeps its line, with the same words, and says so.
        CHECK(shortcut_line(row, all_shortcuts_mask & ~(1U << bit)) == shortcut_line(row, all_shortcuts_mask) + L", unavailable");
        CHECK(shortcut_line(row, 1U << bit) == shortcut_line(row, all_shortcuts_mask));
        for (unsigned other = 0; other < row; ++other)
            CHECK(std::wstring(shortcut_rows[row].action) != shortcut_rows[other].action &&
                  std::wstring(shortcut_chord(bit)) != shortcut_chord(shortcut_rows[other].bit));
        CHECK(std::wstring(shortcut_rows[row].action).find(L'&') == std::wstring::npos);
    }
    CHECK(seen == all_shortcuts_mask);
    // "Unavailable" is explained only when a line says it, and without a claimed cause.
    CHECK(shortcut_note(all_shortcuts_mask) == L"These work from any app.");
    CHECK(shortcut_note(all_shortcuts_mask | (1U << 20)) == shortcut_note(all_shortcuts_mask));
    for (const auto mask : {0U, 1U, all_shortcuts_mask & ~(1U << 4)})
        CHECK(shortcut_note(mask) == L"These work from any app. Unavailable means OkuRead could not get that key, usually "
                                     L"because another app uses it. The buttons and the tray menu still work.");
    // The button's help says so before the list is opened, with a count and no cause.
    CHECK(refused_shortcuts(all_shortcuts_mask) == 0 && refused_shortcuts(all_shortcuts_mask | (1U << 20)) == 0 &&
          refused_shortcuts(0) == 9 && refused_shortcuts(all_shortcuts_mask & ~((1U << 2) | (1U << 4))) == 2);
    CHECK(shortcuts_help(all_shortcuts_mask) == L"Show or hide the list of keyboard shortcuts.");
    CHECK(shortcuts_help(all_shortcuts_mask & ~(1U << 4)) ==
          L"Show or hide the list of keyboard shortcuts. 1 of them is unavailable; the list says which.");
    CHECK(shortcuts_help(all_shortcuts_mask & ~((1U << 2) | (1U << 4))) ==
          L"Show or hide the list of keyboard shortcuts. 2 of them are unavailable; the list says which.");
    CHECK(shortcuts_help(0) == L"Show or hide the list of keyboard shortcuts. 9 of them are unavailable; the list says which.");
    // Read document's own keys: one row each, and every row names the window.
    CHECK(document_keys.size() == 4 && std::wstring(document_keys_note) == L"These work only inside Read document.");
    CHECK(document_key_line(0) == L"Refresh in Read document: F5");
    CHECK(document_key_line(1) == L"Larger text in Read document: Ctrl+Plus");
    CHECK(document_key_line(2) == L"Smaller text in Read document: Ctrl+Minus");
    CHECK(document_key_line(3) == L"Default text size in Read document: Ctrl+0");
    for (unsigned i = 0; i < document_keys.size(); ++i)
    {
        CHECK(document_key_line(i).find(L"Read document") != std::wstring::npos && document_key_line(i).find(L'&') == std::wstring::npos);
        // None of them is a chord Windows registers for OkuRead.
        for (unsigned bit = 0; bit < shortcut_count; ++bit)
            CHECK(std::wstring(document_keys[i].key) != shortcut_chord(bit));
    }
}
} // namespace
int main()
{
    settings_lists_every_shortcut();
    setup_shows_the_time_so_far();
    auto_starts_off_and_needs_enable();
    one_shot_schedules_after_completion();
    long_read_builds_no_backlog();
    pause_waits_a_full_interval();
    pause_during_read_stays_disarmed();
    user_pause_survives_settings_and_auto_changes();
    failure_and_close_disarm_without_rearm();
    changed_interval_applies_from_change();
    fps_counts_read_time_without_a_backlog();
    fastest_refresh_obeys_pause_failure_and_close();
    speech_policy();
    settings_defaults_and_bounds();
    settings_round_trip_and_corruption();
    palettes_meet_contrast();
    high_contrast_always_wins();
    toolbar_reflows();
    selected_strip_reflows();
    brand_is_never_cut();
    flyout_stays_in_work_area();
    brief_status_is_short_and_keeps_the_details();
    tray_repeats_the_state();
    stable_labels();
    preparation_checkpoints_and_wire_bounds();
    std::printf("{\"event\":\"native_toolbar_tests\",\"passed\":true,\"checks\":%d}\n", checks);
    return 0;
}
