#pragma once
#include "overlay_surface.hpp"
#include "reading_hosts.hpp"
#include "retained_overlay.hpp"
#include <initguid.h>
#include <oleacc.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <span>

namespace okuread::reading_fixture::native
{
inline constexpr wchar_t block_class[] = L"OkuReadSourceReadingBlock-v1";
// Same rectangle union as the former balanced merge here; the shared builder
// in overlay_surface.hpp keeps that merge as its fallback construction.
inline HRGN merged_region(std::span<const RECT> boxes)
{
    return words_region(boxes);
}
// One hidden top-level window per monitor per generation. It owns input shape,
// capture policy and visibility for every paragraph on that monitor. It never
// spans two monitors. Auto may retain its HWND when bounds are unchanged;
// changed word regions are staged separately. Changed children always get
// fresh stock providers, while identical children keep their reading identity.
struct ReadingHost
{
    SourceBox monitor, bounds;
    HWND root{};
    HRGN words{};
    std::optional<RECT> clipped;
    std::optional<bool> holds_clicks;
    unsigned mode_updates{};
    unsigned clip_updates{};
    unsigned next_child_id{0x10000}; // Staged and retained children never share an ID.
    ReadingHost(SourceBox display, SourceBox area) : monitor(display), bounds(area)
    {
    }
    ~ReadingHost()
    {
        if (root && IsWindow(root))
            DestroyWindow(root);
        if (words)
            DeleteObject(words);
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
    {
        auto *self = reinterpret_cast<ReadingHost *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<ReadingHost *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        menu_exposure(message);
        if (message == WM_CLOSE)
        {
            if (const auto owner = GetWindow(window, GW_OWNER))
                PostMessageW(owner, WM_CLOSE, 0, 0);
            return 0;
        }
        if (message == WM_DPICHANGED && self)
        {
            const auto b = self->bounds;
            SetWindowPos(window, nullptr, b.x, b.y, b.width, b.height, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        // Windows routes client hits through the clipped word region. Stock
        // STATIC children forward WM_SETCURSOR here before choosing a cursor.
        if (message == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && self && self->holds_clicks.value_or(false))
        {
            if (const auto hand = LoadCursorW(nullptr, IDC_HAND))
            {
                SetCursor(hand);
                return TRUE;
            }
        }
        return DefWindowProcW(window, message, wp, lp);
    }
    void mode(bool holds)
    {
        if(holds_clicks==holds)return;
        // The word region supplies shape. Constant alpha avoids allocating a
        // CPU bitmap merely for transparent hit targets.
        demand(SetLayeredWindowAttributes(root, 0, holds ? 1 : 0, LWA_ALPHA) != FALSE,
               "Native paragraph alpha policy failed.");
        holds_clicks=holds;
        SetPropW(root,L"OkuRead.Latency.ModeUpdates",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(++mode_updates)));
    }
    void create(HWND owner, bool screenshots=true,WindowTiming* timing=nullptr)
    {
        auto phase=timing?WindowTiming::now():0;
        const auto b = bounds;
        demand(b.width>0 && b.height>0 && b.width<=8192 && b.height<=8192 &&
               std::uint64_t(b.width)*b.height<=maximum_reading_host_pixels,
               "Native reading host exceeds its extent budget.");
        // Keep the redirection surface. WS_EX_NOREDIRECTIONBITMAP makes an
        // alpha-0 word stop passing clicks through (source_blocks oracle).
        root = CreateWindowExW(WS_EX_LAYERED, block_class, L"OkuRead snapshot text", WS_POPUP | WS_SYSMENU, b.x, b.y,
                               b.width, b.height, owner, nullptr, GetModuleHandleW(nullptr), this);
        demand(root != nullptr, "Native reading host failed.");
        if(timing)timing->mark(WindowTiming::target_create,phase);
        demand(SetWindowDisplayAffinity(root, screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE) != FALSE, "Native paragraph screenshot policy failed.");
        if(timing)timing->mark(WindowTiming::target_policy,phase);
        mode(false);
        if(timing)timing->mark(WindowTiming::target_mode,phase);
    }
    // Every paragraph's child now exists; only word boxes may discover them.
    void seal(std::span<const RECT> boxes,WindowTiming* timing=nullptr)
    {
        auto phase=timing?WindowTiming::now():0;
        demand(!boxes.empty(), "Native reading host has no words.");
        words = merged_region(boxes);
        demand(words != nullptr, "Native reading host region failed.");
        if(timing)timing->mark(WindowTiming::target_region,phase);
    }
    void exclude(RECT controls)
    {
        if(clip_words(root,bounds,words,controls,clipped))
            SetPropW(root,L"OkuRead.Latency.ClipUpdates",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(++clip_updates)));
    }
    void hide() noexcept
    {
        if (root)
            ShowWindow(root, SW_HIDE);
    }
};
// Use the same system STATIC Text provider that the owner has read. One
// element now names the whole related paragraph, with original line breaks.
// It intentionally does not claim a TextPattern, caret or selection contract.
// Declare hosts before targets: the child must outlive its annotation removal.
struct BlockTarget : OwnedReadingBlock
{
    ReadingHost &host;
    HWND body{};
    bool word_shaped{};
    HRGN shape{}; // Owned copy; Windows receives a duplicate for rollback.
    winrt::com_ptr<IAccPropServices> names;
    BlockTarget(const SourceLines &value, const ReadingBlock &paragraph, ReadingHost &parent)
        : OwnedReadingBlock(value,paragraph), host(parent)
    {
    }
    ~BlockTarget()
    {
        if(shape)DeleteObject(shape);
        // Remove annotations while their owned HWND still exists; handles may
        // be reused by a later snapshot. The host destroys the child itself.
        // Teardown must not throw.
        if (names && body && IsWindow(body))
        {
            const MSAAPROPID properties[]{PROPID_ACC_NAME, Name_Property_GUID};
            names->ClearHwndProps(body, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, properties, 2);
        }
        // A retained host can outlive a changed paragraph. Retiring the child
        // here prevents stale names and invisible children accumulating in it.
        if(body && IsWindow(body))DestroyWindow(body);
    }
    void create(unsigned index, IAccPropServices *properties,bool overlapping,WindowTiming* timing=nullptr,bool hidden=false,bool legacy=false)
    {
        auto phase=timing?WindowTiming::now():0;
        const auto b = block.bounds;
        body =
            CreateWindowExW(0, L"STATIC", block.text.c_str(), WS_CHILD | (hidden?0:WS_VISIBLE) | SS_LEFT | SS_NOPREFIX | SS_NOTIFY,
                            b.x - host.bounds.x, b.y - host.bounds.y, b.width, b.height, host.root,
                            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(host.next_child_id++)),
                            GetModuleHandleW(nullptr), nullptr);
        demand(body && SetWindowSubclass(body, Surface::text_procedure, 1, 0), "Native paragraph Text child failed.");
        SetPropW(body, L"OkuReadBlocks.Index", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(index + 1)));
        if(timing)timing->mark(WindowTiming::target_child,phase);
        demand(properties != nullptr, "Native paragraph name service is unavailable.");
        names.copy_from(properties);
        // A caption can be interpreted as a mnemonic by accessibility proxies,
        // even with SS_NOPREFIX. Publish literal OCR text explicitly through
        // the stock control's documented annotation mechanism. Keep the exact
        // UIA oracle; never strip punctuation to make a comparison pass.
        for (const auto property : {PROPID_ACC_NAME, Name_Property_GUID})
            winrt::check_hresult(names->SetHwndPropStr(body, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                       property, block.text.c_str()));
        if(timing)timing->mark(WindowTiming::target_names,phase);
        prepare_shape(overlapping);
        // Fresh STATICs have no window region. Resetting that absent region
        // crosses USER/GDI for every nonoverlapping paragraph unnecessarily.
        // place() still clears an old shape on retained geometry changes.
        if(shape || legacy)demand(apply_shape(),"Native paragraph word region failed.");
        if(timing)timing->mark(WindowTiming::target_region,phase);
    }
    void prepare_shape(bool overlapping) {
        word_shaped=overlapping;
        if(!overlapping)return;
        const auto b=block.bounds;
        // Interleaved paragraphs share a host, so z-order alone would answer
        // for the wrong one. Only their own word targets may be discovered
        // (round 10: an unsure word's target is its row's band, not the
        // detector's taller box; ReadingBlock::targets).
        std::vector<RECT> boxes;
        std::size_t k{};
        for (const auto line : block.lines)
            for (const auto &word : source.lines[line].words)
            {
                const auto box = k < block.targets.size() ? block.targets[k] : word.box;
                ++k;
                boxes.push_back({box.x - b.x, box.y - b.y, static_cast<LONG>(box.right() - b.x),
                                 static_cast<LONG>(box.bottom() - b.y)});
            }
        shape = merged_region(boxes);
        demand(shape != nullptr, "Native paragraph word region failed.");
    }
    bool apply_shape() noexcept {
        if(!shape)return SetWindowRgn(body,nullptr,FALSE)!=0;
        const auto copy=CreateRectRgn(0,0,0,0);
        if(!copy)return false;
        if(CombineRgn(copy,shape,nullptr,RGN_COPY)==ERROR || !SetWindowRgn(body,copy,FALSE)){
            DeleteObject(copy);return false;
        }
        return true;
    }
    // A same-Name provider keeps its HWND when only geometry changes. The
    // staged object then owns the OLD layout, so rollback needs no allocation
    // or new OCR evidence. Never use this for changed text.
    void swap_layout(BlockTarget& staged) noexcept {
        using std::swap;
        swap(source,staged.source);swap(block,staged.block);swap(source_indices,staged.source_indices);
        swap(word_shaped,staged.word_shaped);swap(shape,staged.shape);
    }
    bool place() noexcept {
        const auto b=block.bounds;
        return SetWindowPos(body,nullptr,b.x-host.bounds.x,b.y-host.bounds.y,b.width,b.height,
                            SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER)!=FALSE && apply_shape();
    }
};
} // namespace okuread::reading_fixture::native
