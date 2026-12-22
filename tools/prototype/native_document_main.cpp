#include "document.hpp"
#include "app_icon.hpp"
#include "private_paint.hpp"
#include "isolated_desktop.hpp"
#include "text_validation.hpp"
#include "toolbar_paint.hpp"
#include "native_workflow.hpp"
#include <richedit.h>
#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <uiautomation.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <ole2.h>
#include <winrt/base.h>
#include <cmath>
#include <string_view>

namespace {
using namespace okuread::native_app;
using namespace okuread::native_ui;
constexpr wchar_t document_class[]=L"OkuReadNativeDocument-v1";
constexpr UINT_PTR smaller_id=1003,larger_id=1004,size_status_id=1006,testing_badge_id=1009;
constexpr wchar_t testing_badge_text[]=L"Screenshot testing on";
struct Window {
    DocumentHeader header;std::wstring text;int points{document_default_size},default_points{document_default_size},rule_y_{};
    // Windows text scale (percent) for the controls; the reading size is separate.
    int text_scale{100},control_px{},min_client_width{},min_client_height{};
    HWND root{},summary{},badge{},edit{},size_status{},smaller{},larger{},refresh{},close{};HFONT font{};bool apartment{},isolated{};
    // Where the person left the window (screen pixels), when the owner knows it.
    bool placed{},zoomed{};RECT place{};
    // The latest read failed; this is the earlier text (header flag 16).
    // With flag 32 there is no snapshot text: the body is the strip's own line
    // for what happened, and the window stays open instead of vanishing.
    [[nodiscard]] bool no_text() const noexcept{return (header.flags&document_flag_no_text)!=0;}
    [[nodiscard]] bool stale() const noexcept{return (header.flags&document_flag_stale)!=0 && !no_text();}
    [[nodiscard]] bool screenshots_allowed() const noexcept{return (header.flags&1U)!=0;}
    // The badge and the title note belong to the test-only path alone (decision 0025).
    [[nodiscard]] bool screenshot_testing() const noexcept{return screenshots_allowed() && !(header.flags&document_flag_quiet_capture);}
    void moved(){PostMessageW(reinterpret_cast<HWND>(header.owner_window),document_moved_message,GetCurrentProcessId(),static_cast<LPARAM>(header.generation));}
    void request_size(UINT message) const{
        PostMessageW(reinterpret_cast<HWND>(header.owner_window),message,GetCurrentProcessId(),static_cast<LPARAM>(header.generation));
    }
    ToolbarStyle style;
    winrt::com_ptr<IAccPropServices> names;
    void clear_accessibility() noexcept{
        if(names && edit && IsWindow(edit)){const MSAAPROPID ids[]{PROPID_ACC_NAME,PROPID_ACC_DESCRIPTION};(void)names->ClearHwndProps(edit,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,ids,2);}
        if(names && size_status && IsWindow(size_status)){
            const MSAAPROPID id=LiveSetting_Property_GUID;
            (void)names->ClearHwndProps(size_status,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,&id,1);
        }
        if(names && refresh && IsWindow(refresh)){const MSAAPROPID id=AcceleratorKey_Property_GUID;(void)names->ClearHwndProps(refresh,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,&id,1);}
    }
    ~Window(){clear_accessibility();if(root)DestroyWindow(root);names=nullptr;if(font)DeleteObject(font);if(apartment)OleUninitialize();}
    // One muted line above the text: what this snapshot holds, when it was
    // read, and the text-size keys that are otherwise shown nowhere.
    [[nodiscard]] static std::wstring counted(std::uint32_t n,const wchar_t* one){
        return std::to_wstring(n)+L" "+one+(n==1?L"":L"s");
    }
    [[nodiscard]] std::wstring read_at() const{
        if(!header.read_time)return {};
        FILETIME utc{static_cast<DWORD>(header.read_time),static_cast<DWORD>(header.read_time>>32)};SYSTEMTIME u{},local{};
        if(!FileTimeToSystemTime(&utc,&u) || !SystemTimeToTzSpecificLocalTime(nullptr,&u,&local))return {};
        wchar_t clock[64]{};if(!GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,TIME_NOSECONDS,&local,nullptr,clock,64))return {};
        return clock;
    }
    [[nodiscard]] std::wstring facts_text() const{
        std::wstring facts;
        // Words only: the same count as the strip's "Ready · N words". The
        // document adds monitor headings, so snapshot lines would not match
        // the lines a person sees here.
        if(header.words)facts=counted(header.words,L"word");
        // A notice for a failed read gives the time it failed, not a read time (Neon, UI round 5).
        const bool failed_notice=no_text() && (header.flags&document_flag_stale)!=0;
        const auto cancelled=okuread::prototype::document_failure(header.flags)==okuread::prototype::WorkflowFailure::setup_cancelled;
        if(const auto clock=read_at();!clock.empty())facts+=(facts.empty()?(failed_notice?(cancelled?L"Cancelled at ":L"Failed at "):L"Read at "):L", read at ")+clock;
        return facts;
    }
    [[nodiscard]] std::wstring summary_text() const{
        // The same words as the strip, where focus and the caret land.
        // After a failed read: the strip's own line for why it failed (Opus, UI round 5).
        if(stale()){
            const auto facts=facts_text();
            const auto why=okuread::prototype::document_failure(header.flags).value_or(okuread::prototype::WorkflowFailure::ocr_worker);
            return okuread::prototype::failure_line(why,true)+(facts.empty()?std::wstring{}:L"\r\n"+facts);
        }
        auto line=facts_text();if(!line.empty())line+=L" · ";
        return line+L"Text size: Ctrl+Plus, Ctrl+Minus, Ctrl+0";
    }
    [[nodiscard]] static std::wstring control_text_of(HWND control){
        std::wstring value(static_cast<std::size_t>(std::max(0,GetWindowTextLengthW(control)))+1,wchar_t{});
        value.resize(static_cast<std::size_t>(std::max(0,GetWindowTextW(control,value.data(),static_cast<int>(value.size())))));return value;
    }
    [[nodiscard]] std::wstring title_text() const{
        // What happened comes before the test-mode suffix, so a cut title keeps it.
        // A failed read is named by its cause, in the strip's own words (Opus, UI
        // round 6): "Setup cancelled, no earlier text", not "read failed".
        std::wstring title=L"OkuRead — Read document";
        const auto why=okuread::prototype::document_failure(header.flags);
        if(no_text())title+=(header.flags&document_flag_stale)?L" — "+okuread::prototype::failure_title(why,false):std::wstring(L" — no text found");
        if(stale())title+=L" — "+okuread::prototype::failure_title(why,true);
        if(screenshot_testing())title+=L" (screenshots allowed)";
        if(const auto facts=facts_text();!facts.empty())title+=L" — "+facts;
        return title;
    }
    // The controls use the strip's font: 11 point times the Windows text scale
    // (decision 0008: controls keep the requested text scale through 225 %).
    [[nodiscard]] int dpi() const{return static_cast<int>(GetDpiForWindow(root));}
    [[nodiscard]] int requested_control_px() const{return static_cast<int>(std::lround(MulDiv(11,dpi(),72)*text_scale/100.0));}
    [[nodiscard]] static HFONT control_font(int px){
        return CreateFontW(-px,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,DEFAULT_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    }
    void apply_button_font(int px){
        if(font && px==control_px && style.dpi==dpi())return;
        const auto next=control_font(px);
        if(!next)return;
        const auto previous=font;font=next;control_px=px;style.fonts(font,px,dpi());
        for(const auto child:{summary,badge,size_status,smaller,larger,refresh,close})
            if(child)SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
        if(previous)DeleteObject(previous);
        SetPropW(root,L"OkuRead.Test.ControlFont",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(px)));
        SetPropW(root,L"OkuRead.Test.ControlFontRequested",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(requested_control_px())));
    }
    void paint_surface(HDC dc) const{
        if(!style.window)return;
        RECT area{};GetClientRect(root,&area);
        FillRect(dc,&area,style.window);
        if(rule_y_>0 && rule_y_<area.bottom){
            const auto line_h=std::max(1,style.scale(1));
            const auto inset=style.scale(10);
            const RECT rule{inset,rule_y_,std::max<LONG>(inset,area.right-inset),rule_y_+line_h};
            const auto brush=CreateSolidBrush(colorref(style.palette.high_contrast?style.palette.border:style.palette.edge));
            if(brush){FillRect(dc,&rule,brush);DeleteObject(brush);}
        }
    }
    // Where every control goes at one client width, with the font selected in dc.
    struct Plan {
        std::wstring summary;bool summary_shown{true},badge_inline{};
        LONG line{},summary_w{},summary_h{},badge_w{},badge_h{},top{};
        bool inline_status{};LONG status_w{},status_text_h{},status_row{},size_w{},size_h{};
        bool stack{};LONG refresh_h{},close_h{},actions_h{},chrome{},min_width{};
    };
    [[nodiscard]] static std::wstring label_of(HWND control){auto label=compact_text(control,false,false);std::erase(label,L'&');return label;}
    [[nodiscard]] static LONG widest_word(HDC dc,const std::wstring& label){
        LONG widest{};std::size_t start{};
        while(start<label.size()){
            const auto stop=std::min(label.find(L' ',start),label.size());
            if(stop>start)widest=std::max<LONG>(widest,text_extent(dc,label.substr(start,stop-start)).cx);
            start=stop+1;
        }
        return widest;
    }
    [[nodiscard]] Plan measure(HDC dc,const RECT& box,bool with_summary){
        Plan plan;
        const auto pad=style.scale(10),gap=style.scale(8),margin=style.scale(6),row_min=style.scale(44);
        const auto content=std::max<LONG>(1,box.right-2*pad);
        const auto half=std::max<LONG>(1,(content-gap)/2);
        const auto fit=[&](const std::wstring& value,LONG width){return static_cast<LONG>(text_extent(dc,value,static_cast<int>(std::max<LONG>(1,width))).cy);};
        const auto row_height=[&](HWND first,HWND second,LONG width){
            return std::max<LONG>(row_min,std::max(compact_height(dc,style,first,width,false),compact_height(dc,style,second,width,false))+style.scale(6));
        };
        plan.line=text_extent(dc,L"Ag").cy;
        // Narrowest client that keeps every word of every button label whole in a
        // half-width button (with a few pixels to spare for rounding).
        LONG word{};for(const auto button:{smaller,larger,refresh,close})word=std::max(word,widest_word(dc,label_of(button)));
        plan.min_width=2*pad+gap+2*(word+style.scale(24));
        // Summary and screenshot-testing badge. At large text the key hint goes
        // first; when the text has no room the facts line goes too (the title
        // keeps them). A failed read is always said.
        const auto full_w=std::max<LONG>(1,content-2*margin);
        const auto facts=facts_text();
        const auto short_form=[&](std::wstring value,LONG width){
            if(fit(value,width)>plan.line && !stale() && !facts.empty())value=facts;
            return value;
        };
        plan.summary_shown=with_summary || stale();
        plan.summary=summary_text();
        const auto badge_one=badge?static_cast<LONG>(text_extent(dc,testing_badge_text).cx):0;
        if(badge && plan.summary_shown && badge_one<=content/2){
            const auto width=full_w-badge_one-gap;const auto value=short_form(plan.summary,width);
            if(width>0 && fit(value,width)<=plan.line){plan.badge_inline=true;plan.summary=value;plan.summary_w=width;}
        }
        if(!plan.badge_inline){plan.summary_w=full_w;plan.summary=short_form(plan.summary,full_w);}
        plan.summary_h=plan.summary_shown?std::min<LONG>(fit(plan.summary,plan.summary_w),3*plan.line):0;
        plan.badge_w=plan.badge_inline?badge_one:full_w;
        plan.badge_h=badge?(plan.badge_inline?plan.line:fit(testing_badge_text,full_w)):0;
        plan.top=pad;
        if(plan.summary_shown)plan.top+=std::max<LONG>(plan.summary_h,plan.badge_inline?plan.badge_h:0)+gap/2;
        if(badge && !plan.badge_inline)plan.top+=plan.badge_h+gap/2;
        // Text size row: the status beside the buttons when it fits, else above them.
        plan.status_w=std::max(text_extent(dc,L"Text size 12 points, smallest").cx,text_extent(dc,L"Text size 72 points, largest").cx);
        const auto size_min=std::max(compact_width(dc,style,smaller,false),compact_width(dc,style,larger,false));
        const auto inline_w=(content-plan.status_w-2*gap)/2;
        plan.inline_status=inline_w>=size_min;
        plan.size_w=plan.inline_status?std::min<LONG>(inline_w,size_min+2*pad):half;
        plan.status_text_h=plan.inline_status?plan.line:fit(L"Text size 12 points, smallest",content);
        plan.status_row=plan.inline_status?0:plan.status_text_h+gap/2;
        plan.size_h=std::max<LONG>(row_height(smaller,larger,plan.size_w),plan.inline_status?plan.status_text_h:0);
        // Actions side by side, their labels wrapping; stacked only when a word cannot fit.
        for(const auto [button,glyph]:{std::pair{refresh,L'\xE72C'},std::pair{close,L'\xE711'}}){
            set_control_icon(button,glyph);
            if(compact_width(dc,style,button,false)>half)RemovePropW(button,L"OkuRead.Icon");
        }
        plan.stack=widest_word(dc,label_of(refresh))+style.scale(20)>half || widest_word(dc,label_of(close))+style.scale(20)>half;
        if(plan.stack){
            for(const auto [button,glyph]:{std::pair{refresh,L'\xE72C'},std::pair{close,L'\xE711'}}){
                set_control_icon(button,glyph);
                if(compact_width(dc,style,button,false)>content)RemovePropW(button,L"OkuRead.Icon");
            }
            plan.refresh_h=std::max<LONG>(row_min,compact_height(dc,style,refresh,content,false)+style.scale(6));
            plan.close_h=std::max<LONG>(row_min,compact_height(dc,style,close,content,false)+style.scale(6));
            plan.actions_h=plan.refresh_h+gap+plan.close_h;
        }else plan.actions_h=row_height(refresh,close,half);
        plan.chrome=plan.top+pad+plan.status_row+plan.size_h+gap+plan.actions_h+pad;
        return plan;
    }
    // The reading pane's floor: a third of the client height, and two lines at
    // the reading size the document opened with, but never more than half.
    [[nodiscard]] LONG two_lines() const{return 2*MulDiv(default_points*4,dpi(),72*3);}
    [[nodiscard]] LONG pane_floor(LONG client_height) const{
        const LONG two_lines=this->two_lines();
        return std::min<LONG>(std::max<LONG>(client_height/3,two_lines),client_height/2);
    }
    void layout(){
        RECT box{};GetClientRect(root,&box);
        if(box.right<=0 || box.bottom<=0)return;
        const auto requested=requested_control_px(),smallest=std::min(requested,MulDiv(11,dpi(),72));
        const auto floor=pane_floor(box.bottom);
        // Reflow first: wrap and stack the buttons, drop the key hint, then the
        // facts line. Only when the pane still has no room do the controls'
        // words get smaller, one pixel at a time, never below the 100 % size.
        Plan plan;int px=requested;
        const auto dc=GetDC(root);
        for(bool with_summary=true;;){
            const auto trial=(font && px==control_px)?font:control_font(px);
            if(!trial)break;
            {GdiPick picked(dc,trial);plan=measure(dc,box,with_summary);}
            if(trial!=font)DeleteObject(trial);
            if(px==requested && with_summary)min_client_width=plan.min_width;
            if(box.bottom-plan.chrome>=floor)break;
            // The facts line goes before the words get smaller, also at 100 %.
            if(with_summary && !stale()){with_summary=false;continue;}
            if(px<=smallest)break;
            --px;
        }
        // Never shorter than the most compact controls plus two lines of text.
        min_client_height=plan.chrome+two_lines();
        ReleaseDC(root,dc);
        apply_button_font(px);
        const auto pad=style.scale(10),gap=style.scale(8),margin=style.scale(6);
        const auto content=std::max<LONG>(1,box.right-2*pad);
        const auto half=std::max<LONG>(1,(content-gap)/2);
        const auto actions_y=box.bottom-pad-plan.actions_h;
        const auto size_y=actions_y-gap-plan.size_h;
        const auto footer_y=size_y-plan.status_row;
        rule_y_=footer_y-std::max(1,pad/2);
        if(control_text_of(summary)!=plan.summary)SetWindowTextW(summary,plan.summary.c_str());
        ShowWindow(summary,plan.summary_shown?SW_SHOWNA:SW_HIDE);
        MoveWindow(summary,pad+margin,pad,std::max<LONG>(1,plan.summary_w),std::max<LONG>(1,plan.summary_h),TRUE);
        if(badge){
            const auto badge_y=plan.badge_inline || !plan.summary_shown?pad:pad+plan.summary_h+gap/2;
            const auto badge_x=plan.badge_inline?pad+content-margin-plan.badge_w:pad+margin;
            MoveWindow(badge,badge_x,badge_y,plan.badge_w,plan.badge_h,TRUE);
        }
        MoveWindow(edit,pad,plan.top,content,std::max<LONG>(1,footer_y-pad-plan.top),TRUE);
        SendMessageW(edit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(margin,margin));
        const auto status_y=plan.status_row?footer_y:size_y+(plan.size_h-plan.status_text_h)/2;
        MoveWindow(size_status,pad,status_y,plan.status_row?content:plan.status_w,plan.status_text_h,TRUE);
        // Beside the status the two size buttons sit at the right edge.
        const auto smaller_x=plan.status_row?pad:pad+content-2*plan.size_w-gap;
        MoveWindow(smaller,smaller_x,size_y,plan.size_w,plan.size_h,TRUE);
        MoveWindow(larger,smaller_x+plan.size_w+gap,size_y,plan.size_w,plan.size_h,TRUE);
        if(plan.stack){
            MoveWindow(refresh,pad,actions_y,content,plan.refresh_h,TRUE);
            MoveWindow(close,pad,actions_y+plan.refresh_h+gap,content,plan.close_h,TRUE);
        }else{
            MoveWindow(refresh,pad,actions_y,half,plan.actions_h,TRUE);
            MoveWindow(close,pad+half+gap,actions_y,content-half-gap,plan.actions_h,TRUE);
        }
        InvalidateRect(root,nullptr,TRUE);
    }
    void appearance(){
        const bool forced_hc=(header.flags&8U)!=0;
        const bool want_dark=(header.flags&4U)!=0;
        const auto palette=resolve_palette(want_dark?okuread::prototype::Appearance::dark:okuread::prototype::Appearance::light,
            !want_dark,system_contrast(forced_hc));
        style.apply(palette);
        caption_theme(root,palette);
        const auto stored=[](Rgb c){return reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(0x1000000U|colorref(c)));};
        SetPropW(root,L"OkuRead.Test.WindowColor",stored(palette.window));
        SetPropW(root,L"OkuRead.Test.TextColor",stored(palette.text));
        if(palette.high_contrast)SetWindowTheme(edit,nullptr,nullptr);
        else SetWindowTheme(edit,luminance(palette.window)<0.5?L"DarkMode_Explorer":L"Explorer",nullptr);
        SendMessageW(edit,EM_SETBKGNDCOLOR,0,colorref(palette.window));
        CHARFORMAT2W f{};f.cbSize=sizeof(f);f.dwMask=CFM_COLOR;f.dwEffects=0;f.crTextColor=colorref(palette.text);
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&f));
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&f));
        RedrawWindow(root,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
    }
    void resize_font(int value){points=value;CHARFORMAT2W f{};f.cbSize=sizeof(f);f.dwMask=CFM_SIZE|CFM_FACE;f.yHeight=points*20;wcscpy_s(f.szFaceName,L"Segoe UI");
        SendMessageW(edit,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&f));SendMessageW(edit,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&f));}
    // Where the reader is: caret and the first character of the first visible
    // line (Opus, round 4). Posted to the owner, never sent, so a document
    // reopened for the same snapshot (after a failed read, Resume, a size
    // change) opens at the same place. No timer runs while nothing changes: a
    // change in the selection or a scroll is reported once it has settled, and
    // the place is reported again before Refresh, on deactivation and on close.
    static constexpr UINT_PTR place_timer=7;
    std::uint64_t reported_place{~0ULL};
    [[nodiscard]] std::uint64_t current_place() const{
        CHARRANGE range{};SendMessageW(edit,EM_EXGETSEL,0,reinterpret_cast<LPARAM>(&range));
        const auto first=SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0);
        const auto top=std::max<LRESULT>(0,SendMessageW(edit,EM_LINEINDEX,static_cast<WPARAM>(first),0));
        return static_cast<std::uint32_t>(std::max<LONG>(0,range.cpMin))|(static_cast<std::uint64_t>(top)<<32);
    }
    void report_place(){
        if(!root || !edit || !IsWindow(edit))return;
        KillTimer(root,place_timer);
        const auto now=current_place();if(now==reported_place)return;reported_place=now;
        // LPARAM: this process id (high 32 bits) and the generation's low 32 bits.
        static_assert(sizeof(WPARAM)==8 && sizeof(LPARAM)==8);
        const auto sender=(static_cast<std::uint64_t>(GetCurrentProcessId())<<32)|static_cast<std::uint32_t>(header.generation);
        PostMessageW(reinterpret_cast<HWND>(header.owner_window),document_place_message,static_cast<WPARAM>(now),static_cast<LPARAM>(sender));
        if(isolated)SetPropW(root,L"OkuRead.Test.PlaceReports",reinterpret_cast<HANDLE>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.PlaceReports"))+1));
    }
    void place_changed(){if(root)SetTimer(root,place_timer,250,nullptr);}
    void restore_caret(){
        const auto limit=static_cast<LONG>(text.size());
        const auto caret=std::min<LONG>(static_cast<LONG>(std::min<std::uint32_t>(header.caret,0x7fffffff)),limit);
        CHARRANGE selection{caret,caret};SendMessageW(edit,EM_EXSETSEL,0,reinterpret_cast<LPARAM>(&selection));
    }
    // The first visible line can only be restored once the window has its size.
    void restore_top(){
        const auto limit=static_cast<LONG>(text.size());
        const auto top=std::min<LONG>(static_cast<LONG>(std::min<std::uint32_t>(header.top,0x7fffffff)),limit);
        {   // Line 0 too: the reader may have scrolled back to the top.
            const auto line=SendMessageW(edit,EM_EXLINEFROMCHAR,0,top);
            const auto current=SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0);
            if(line>=0 && line!=current)SendMessageW(edit,EM_LINESCROLL,0,line-current);
        }
        reported_place=current_place();
    }
    void update_size_status(const wchar_t* limit=L""){
        SetWindowTextW(size_status,(L"Text size "+std::to_wstring(points)+L" points"+limit).c_str());
        SetPropW(root,L"OkuRead.Test.Points",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(points)));
    }
    // Size limits are said ("smallest", "largest"), also when pressed again at
    // the limit. Both buttons stay enabled, so focus never moves under the person.
    void change_size(int value){
        const auto target=std::clamp(value,document_min_size,document_max_size);
        const wchar_t* limit=value<=document_min_size?L", smallest":value>=document_max_size?L", largest":L"";
        if(points==target && !*limit)return;
        const auto first=SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0);
        const auto start=points==target?-1:SendMessageW(edit,EM_LINEINDEX,static_cast<WPARAM>(first),0);
        if(points!=target)resize_font(target);
        if(start>=0){
            const auto line=SendMessageW(edit,EM_EXLINEFROMCHAR,0,start);
            const auto current=SendMessageW(edit,EM_GETFIRSTVISIBLELINE,0,0);
            if(line>=0 && line!=current)SendMessageW(edit,EM_LINESCROLL,0,line-current);
        }
        update_size_status(limit);
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,size_status,OBJID_CLIENT,CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,size_status,OBJID_CLIENT,CHILDID_SELF);
    }
    static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wp,LPARAM lp) noexcept{
        auto* self=reinterpret_cast<Window*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){self=static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);self->root=window;SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self)return DefWindowProcW(window,message,wp,lp);
        try{switch(message){
            case private_paint_message:if(self->isolated && wp==1001)private_paint(window,1001);return 0;
            case WM_APP+200:if(self->isolated)Sleep(INFINITE);return 0;
            case private_image_message:
                // Private design evidence only (OKUREAD_UI_IMAGES): this window prints itself.
                if(self->isolated){
                    wchar_t folder[512]{};const auto length=GetEnvironmentVariableW(L"OKUREAD_UI_IMAGES",folder,512);
                    if(length && length<512){
                        private_window_image(window,std::filesystem::path(folder)/(L"ui-"+std::to_wstring(static_cast<unsigned>(lp))+L"-document.bmp"));
                        SetPropW(window,L"OkuRead.Test.ImageSaved",reinterpret_cast<HANDLE>(1));
                    }
                }
                return 0;
            case document_activate_message:
                if(wp==self->header.owner_pid && static_cast<std::uint64_t>(lp)==self->header.generation){
                    ShowWindow(window,IsIconic(window)?SW_RESTORE:SW_SHOW);SetForegroundWindow(window);SetFocus(self->edit);
                    if(self->isolated){const auto serial=reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.Test.Refocused"));SetPropW(window,L"OkuRead.Test.Refocused",reinterpret_cast<HANDLE>(serial+1));}
                }return 0;
            case document_size_applied_message:
                if(wp==self->header.owner_pid && lp>=document_min_size && lp<=document_max_size)
                    self->change_size(static_cast<int>(lp));
                return 0;
            case WM_ENTERMENULOOP:case WM_EXITMENULOOP:
                // System menus are not capture-excluded; the owner's barrier flushes after them.
                PostMessageW(reinterpret_cast<HWND>(self->header.owner_window),document_exposure_message,GetCurrentProcessId(),static_cast<LPARAM>(self->header.generation));break;
            case WM_ERASEBKGND:
                if(self->style.window){self->paint_surface(reinterpret_cast<HDC>(wp));return 1;}
                break;
            case WM_PAINT:
                if(self->style.window){PAINTSTRUCT paint{};const auto dc=BeginPaint(window,&paint);self->paint_surface(dc);EndPaint(window,&paint);return 0;}
                break;
            case WM_PRINTCLIENT:
                if(self->style.window){self->paint_surface(reinterpret_cast<HDC>(wp));return 0;}
                break;
            case WM_CTLCOLORSTATIC:
                if(self->style.window){
                    const auto child=reinterpret_cast<HWND>(lp);
                    const bool muted=((child==self->summary && !self->stale()) || child==self->badge) && !self->style.palette.high_contrast;
                    SetTextColor(reinterpret_cast<HDC>(wp),colorref(muted?self->style.palette.muted:self->style.palette.text));
                    SetBkColor(reinterpret_cast<HDC>(wp),colorref(self->style.palette.window));
                    return reinterpret_cast<LRESULT>(self->style.window);
                }
                break;
            case WM_SIZE:
                if(self->edit && self->font)self->layout();
                // Maximize and restore are placements the person chose too.
                if(self->edit && wp!=SIZE_MINIMIZED && (wp==SIZE_MAXIMIZED)!=self->zoomed){self->zoomed=wp==SIZE_MAXIMIZED;self->moved();}
                return 0;
            case WM_EXITSIZEMOVE:self->moved();return 0;
            case WM_GETMINMAXINFO:
                // Never narrower than the width at which every button word stays whole,
                // unless the work area itself is narrower.
                if(self->min_client_width>0){
                    RECT frame{0,0,self->min_client_width,1};
                    if(AdjustWindowRectExForDpi(&frame,static_cast<DWORD>(GetWindowLongPtrW(window,GWL_STYLE)),FALSE,static_cast<DWORD>(GetWindowLongPtrW(window,GWL_EXSTYLE)),GetDpiForWindow(window))){
                        MONITORINFO monitor{sizeof(monitor)};
                        auto wide=frame.right-frame.left;
                        if(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor))wide=std::min<LONG>(wide,monitor.rcWork.right-monitor.rcWork.left);
                        auto& track=reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize;track.x=std::max<LONG>(track.x,wide);
                        RECT tall{0,0,1,std::max(1,self->min_client_height)};
                        if(self->min_client_height>0 && AdjustWindowRectExForDpi(&tall,static_cast<DWORD>(GetWindowLongPtrW(window,GWL_STYLE)),FALSE,static_cast<DWORD>(GetWindowLongPtrW(window,GWL_EXSTYLE)),GetDpiForWindow(window))){
                            auto high=tall.bottom-tall.top;
                            if(GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor))high=std::min<LONG>(high,monitor.rcWork.bottom-monitor.rcWork.top);
                            track.y=std::max<LONG>(track.y,high);
                        }
                    }
                }
                return 0;
            case WM_DPICHANGED:{
                app_window_icons(window);
                const auto bounds=reinterpret_cast<const RECT*>(lp);
                SetWindowPos(window,nullptr,bounds->left,bounds->top,bounds->right-bounds->left,bounds->bottom-bounds->top,SWP_NOZORDER|SWP_NOACTIVATE);
                if(self->edit){self->apply_button_font(self->requested_control_px());self->layout();RedrawWindow(window,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);}
                return 0;
            }
            case WM_SETFOCUS:if(self->edit)SetFocus(self->edit);return 0;
            case WM_SYSCOLORCHANGE:case WM_THEMECHANGED:if(self->edit)self->appearance();return 0;
            case WM_NOTIFY:
                if(self->edit && reinterpret_cast<const NMHDR*>(lp)->hwndFrom==self->edit && reinterpret_cast<const NMHDR*>(lp)->code==EN_SELCHANGE){self->place_changed();return 0;}
                break;
            case WM_TIMER:if(wp==place_timer){self->report_place();return 0;}break;
            case WM_ACTIVATE:if(LOWORD(wp)==WA_INACTIVE)self->report_place();break;
            case WM_COMMAND:
                if(self->edit && reinterpret_cast<HWND>(lp)==self->edit && HIWORD(wp)==EN_VSCROLL){self->place_changed();return 0;}
                if(LOWORD(wp)==1002){SendMessageW(window,WM_CLOSE,0,0);return 0;}
                if(LOWORD(wp)==smaller_id){self->request_size(document_size_smaller_message);return 0;}
                if(LOWORD(wp)==larger_id){self->request_size(document_size_larger_message);return 0;}
                // The place goes first: a read that fails reopens this snapshot where the person was.
                if(LOWORD(wp)==1005){self->report_place();PostMessageW(reinterpret_cast<HWND>(self->header.owner_window),document_refresh_message,GetCurrentProcessId(),static_cast<LPARAM>(self->header.generation));return 0;}break;
            case WM_CLOSE:self->report_place();ShowWindow(window,SW_HIDE);PostMessageW(reinterpret_cast<HWND>(self->header.owner_window),document_closed_message,GetCurrentProcessId(),static_cast<LPARAM>(self->header.generation));DestroyWindow(window);return 0;
            case WM_DESTROY:self->clear_accessibility();PostQuitMessage(0);return 0;
            case WM_NCDESTROY:self->root=nullptr;SetWindowLongPtrW(window,GWLP_USERDATA,0);break;
        }}catch(...){ShowWindow(window,SW_HIDE);PostQuitMessage(2);return 0;}
        return DefWindowProcW(window,message,wp,lp);
    }
    int run(){
        const auto library=LoadLibraryExW(L"msftedit.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);require(library!=nullptr,"System reading control unavailable.");
        WNDCLASSEXW type{sizeof(type)};type.lpfnWndProc=procedure;type.hInstance=GetModuleHandleW(nullptr);type.hCursor=LoadCursorW(nullptr,IDC_ARROW);type.hbrBackground=nullptr;type.lpszClassName=document_class;
        app_class_icons(type);
        require(RegisterClassExW(&type)!=0,"Reading frame registration failed.");
        MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromWindow(reinterpret_cast<HWND>(header.owner_window),MONITOR_DEFAULTTOPRIMARY),&monitor)!=FALSE,"Reading monitor unavailable.");
        if(placed)require(GetMonitorInfoW(MonitorFromRect(&place,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Reading monitor unavailable.");
        // 960 by 720 at 100 % scale, in this monitor's pixels, inside its work area.
        const auto owner_dpi=static_cast<int>(GetDpiForWindow(reinterpret_cast<HWND>(header.owner_window)));
        const auto scaled=[&](int value){return MulDiv(value,owner_dpi>0?owner_dpi:96,96);};
        const auto& work=monitor.rcWork;auto width=std::min<LONG>(work.right-work.left,scaled(960)),height=std::min<LONG>(work.bottom-work.top,scaled(720));
        auto left=work.left+(work.right-work.left-width)/2,top=work.top+(work.bottom-work.top-height)/2;
        if(placed){
            // Reopen where the person left it, kept inside the nearest work area.
            // A snapped window overhangs the edge by its invisible resize border.
            const LONG edge=GetSystemMetrics(SM_CXSIZEFRAME)+GetSystemMetrics(SM_CXPADDEDBORDER);
            const LONG room_x=work.right-work.left+2*edge,room_y=work.bottom-work.top+edge;
            width=std::clamp<LONG>(place.right-place.left,std::min<LONG>(room_x,320),room_x);
            height=std::clamp<LONG>(place.bottom-place.top,std::min<LONG>(room_y,240),room_y);
            left=std::clamp<LONG>(place.left,work.left-edge,work.right+edge-width);
            top=std::clamp<LONG>(place.top,work.top,work.bottom+edge-height);
        }
        const auto title=title_text();
        root=CreateWindowExW(WS_EX_TOPMOST|WS_EX_APPWINDOW,document_class,title.c_str(),WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
            left,top,width,height,nullptr,nullptr,type.hInstance,this);
        require(root!=nullptr,"Reading frame failed.");
        app_window_icons(root);
        require(SetWindowDisplayAffinity(root,screenshots_allowed()?WDA_NONE:WDA_EXCLUDEFROMCAPTURE)!=FALSE,"Reading capture policy failed.");
        summary=CreateWindowExW(0,L"STATIC",summary_text().c_str(),WS_CHILD|WS_VISIBLE|SS_LEFT|SS_NOPREFIX,0,0,1,1,root,reinterpret_cast<HMENU>(1007),type.hInstance,nullptr);
        // Decision 0008: screenshot testing is shown in the client area too (the title is cut when narrow).
        if(screenshot_testing()){
            badge=CreateWindowExW(0,L"STATIC",testing_badge_text,WS_CHILD|WS_VISIBLE|SS_LEFT|SS_NOPREFIX,0,0,1,1,root,reinterpret_cast<HMENU>(testing_badge_id),type.hInstance,nullptr);
            require(badge!=nullptr,"Reading controls failed.");
        }
        edit=CreateWindowExW(0,MSFTEDIT_CLASS,L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_VSCROLL|ES_MULTILINE|ES_AUTOVSCROLL|ES_READONLY|ES_NOHIDESEL,
            0,0,1,1,root,reinterpret_cast<HMENU>(1001),type.hInstance,nullptr);
        size_status=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|WS_VISIBLE|SS_LEFT|SS_NOPREFIX,
            0,0,1,1,root,reinterpret_cast<HMENU>(size_status_id),type.hInstance,nullptr);
        // The strip's and the tray's names, with access keys (Alt+S, Alt+L, Alt+R, Alt+C).
        namespace labels=okuread::prototype::workflow_labels;
        smaller=CreateWindowExW(0,L"BUTTON",labels::smaller_text.text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_MULTILINE,
            0,0,1,1,root,reinterpret_cast<HMENU>(smaller_id),type.hInstance,nullptr);
        larger=CreateWindowExW(0,L"BUTTON",labels::larger_text.text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_MULTILINE,
            0,0,1,1,root,reinterpret_cast<HMENU>(larger_id),type.hInstance,nullptr);
        refresh=CreateWindowExW(0,L"BUTTON",labels::refresh.text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_MULTILINE,0,0,1,1,root,reinterpret_cast<HMENU>(1005),type.hInstance,nullptr);
        close=CreateWindowExW(0,L"BUTTON",labels::close_overlay.text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_MULTILINE,0,0,1,1,root,reinterpret_cast<HMENU>(1002),type.hInstance,nullptr);
        require(summary && edit && size_status && smaller && larger && refresh && close,"Reading controls failed.");
        require(SendMessageW(edit,EM_SETTEXTMODE,TM_PLAINTEXT,0)==0,"Reading plain-text mode failed.");SendMessageW(edit,EM_SETUNDOLIMIT,0,0);SendMessageW(edit,EM_EXLIMITTEXT,0,static_cast<LPARAM>(okuread::native_snapshot_wire::maximum_document_characters+1));
        require(SetWindowTextW(edit,text.c_str())!=FALSE,"Reading text publication failed.");
        if(SUCCEEDED(CoCreateInstance(CLSID_AccPropServices,nullptr,CLSCTX_INPROC_SERVER,__uuidof(IAccPropServices),names.put_void()))){
            (void)names->SetHwndPropStr(edit,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,PROPID_ACC_NAME,no_text()?labels::document_status_name:labels::document_text_name);
            // The description is the strip's own line, so it never promises a
            // Refresh that cannot help (Neon, UI round 5).
            const auto why=okuread::prototype::document_failure(header.flags).value_or(okuread::prototype::WorkflowFailure::ocr_worker);
            if(stale() && !no_text()){
                const auto described=okuread::prototype::failure_line(why,true);
                (void)names->SetHwndPropStr(edit,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,PROPID_ACC_DESCRIPTION,described.c_str());
            }
            // A notice has no description: its line is the control's own text,
            // and a screen reader would say it twice (UI round 6 follow-up).
            VARIANT live{};live.vt=VT_I4;live.lVal=1;
            (void)names->SetHwndProp(size_status,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,LiveSetting_Property_GUID,live);
            (void)names->SetHwndPropStr(refresh,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,AcceleratorKey_Property_GUID,L"F5");
        }
        apply_button_font(requested_control_px());require(font!=nullptr,"Reading button font failed.");
        paint_as(refresh,ControlKind::compact_primary,style);
        paint_as(close,ControlKind::compact,style);
        compact_label(smaller,L"&Smaller");
        compact_label(larger,L"&Larger");
        paint_as(smaller,ControlKind::compact,style);
        paint_as(larger,ControlKind::compact,style);
        resize_font(points);update_size_status();appearance();
        BOOL cues=FALSE;SystemParametersInfoW(SPI_GETKEYBOARDCUES,0,&cues,0);
        if(!cues)SendMessageW(root,WM_CHANGEUISTATE,MAKEWPARAM(UIS_SET,UISF_HIDEACCEL),0);
        layout();
        // A window placed narrower than the controls can use widens to their minimum,
        // and stays on its monitor's work area when it does.
        {RECT frame{};GetWindowRect(root,&frame);SetWindowPos(root,nullptr,0,0,frame.right-frame.left,frame.bottom-frame.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
         GetWindowRect(root,&frame);MONITORINFO screen{sizeof(screen)};
         if(GetMonitorInfoW(MonitorFromRect(&frame,MONITOR_DEFAULTTONEAREST),&screen)){
             const auto& area=screen.rcWork;
             const auto x=std::max(area.left,std::min(frame.left,area.right-(frame.right-frame.left)));
             const auto y=std::max(area.top,std::min(frame.top,area.bottom-(frame.bottom-frame.top)));
             if(x!=frame.left || y!=frame.top)SetWindowPos(root,nullptr,x,y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
         }}
        restore_caret();
        SetPropW(root,L"OkuRead.Document.Generation",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(header.generation)));
        SetPropW(root,L"OkuRead.Document.Characters",reinterpret_cast<HANDLE>(text.size()));
        if(stale())SetPropW(root,L"OkuRead.Document.Stale",reinterpret_cast<HANDLE>(1));
        if(no_text())SetPropW(root,L"OkuRead.Document.NoText",reinterpret_cast<HANDLE>(1));
        ShowWindow(root,(header.flags&2)?SW_SHOWNORMAL:SW_SHOWNOACTIVATE);UpdateWindow(root);if(header.flags&2){SetActiveWindow(root);SetForegroundWindow(root);SetFocus(edit);}
        restore_top();SendMessageW(edit,EM_SETEVENTMASK,0,ENM_SELCHANGE|ENM_SCROLL);
        const std::uint32_t ready=0x314b4f44;DWORD done{};require(WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),&ready,4,&done,nullptr) && done==4,"Reading ready acknowledgement failed.");
        // A private test desktop gets no input, so this thread's key state is
        // whatever was held on the real desktop when its queue was made; a
        // held Ctrl or Alt there must not change what a posted test key does.
        if(isolated){BYTE keys[256]{};(void)SetKeyboardState(keys);}
        MSG message{};while(GetMessageW(&message,nullptr,0,0)>0){
            if(message.message==WM_KEYDOWN && message.wParam==VK_ESCAPE){SendMessageW(root,WM_CLOSE,0,0);continue;}
            if(message.message==WM_KEYDOWN && message.wParam==VK_RETURN){
                const auto focused=GetFocus();
                if(focused==refresh || focused==close || focused==smaller || focused==larger){
                    SendMessageW(focused,BM_CLICK,0,0);continue;}
            }
            // F5 refreshes, like Refresh (Alt+R).
            if(message.message==WM_KEYDOWN && message.wParam==VK_F5 && !(GetKeyState(VK_CONTROL)&0x8000) && !(GetKeyState(VK_MENU)&0x8000)){
                if(IsWindowEnabled(refresh))SendMessageW(root,WM_COMMAND,MAKEWPARAM(1005,BN_CLICKED),reinterpret_cast<LPARAM>(refresh));
                continue;}
            if(message.message==WM_KEYDOWN && (GetKeyState(VK_CONTROL)&0x8000)){
                if(message.wParam==VK_ADD || message.wParam==VK_OEM_PLUS){request_size(document_size_larger_message);continue;}
                if(message.wParam==VK_SUBTRACT || message.wParam==VK_OEM_MINUS){request_size(document_size_smaller_message);continue;}
                if(message.wParam=='0' || message.wParam==VK_NUMPAD0){request_size(document_size_reset_message);continue;}
            }
            if(!IsDialogMessageW(root,&message)){TranslateMessage(&message);DispatchMessageW(&message);}
        }
        return static_cast<int>(message.wParam);
    }
};
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
    int count{};auto** args=CommandLineToArgvW(GetCommandLineW(),&count);if(!args)return 2;bool isolated{},placed{};
    int points=document_default_size,default_points=document_default_size,text_scale{};RECT place{};
    try{for(int i=1;i<count;++i){const std::wstring_view arg(args[i]);if(arg==L"--private-document")isolated=true;
        else if(arg==L"--points" && i+1<count)points=std::stoi(args[++i]);
        else if(arg==L"--default-points" && i+1<count)default_points=std::stoi(args[++i]);
        else if(arg==L"--text-scale" && i+1<count)text_scale=std::stoi(args[++i]);
        else if(arg==L"--place" && i+4<count){
            place.left=std::stoi(args[++i]);place.top=std::stoi(args[++i]);const auto wide=std::stoi(args[++i]),high=std::stoi(args[++i]);
            if(wide<=0 || high<=0 || wide>65535 || high>65535 || std::abs(place.left)>1000000 || std::abs(place.top)>1000000){LocalFree(args);return 77;}
            place.right=place.left+wide;place.bottom=place.top+high;placed=true;
        }
        else{LocalFree(args);return 77;}}}catch(...){LocalFree(args);return 77;}LocalFree(args);
    if((isolated && !okuread::prototype::on_isolated_test_desktop()) ||
        points<document_min_size || points>document_max_size ||
        default_points<document_min_size || default_points>document_max_size ||
        (text_scale && (text_scale<100 || text_scale>225)))return 77;
    // Without the owner's text scale, the opening reading size implies it (24 points at 100 %).
    if(!text_scale)text_scale=std::clamp(MulDiv(100,points,document_default_size),100,225);
    try{
        Window window;window.points=points;window.default_points=default_points;window.isolated=isolated;window.placed=placed;window.text_scale=text_scale;window.place=place;auto exact=[](void* out,std::size_t n){auto* cursor=static_cast<std::byte*>(out);while(n){DWORD got{};if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),cursor,static_cast<DWORD>(std::min<std::size_t>(n,65536)),&got,nullptr) || !got)return false;cursor+=got;n-=got;}return true;};
        require(exact(&window.header,sizeof(window.header)),"Reading header missing.");auto& h=window.header;
        require(h.magic==0x33444e4f && h.characters && h.characters<=okuread::native_snapshot_wire::maximum_document_characters && h.owner_pid && h.owner_window && h.generation && (h.flags&~(document_flags_all|okuread::prototype::document_failure_mask|document_flag_quiet_capture))==0 && (!(h.flags&document_flag_quiet_capture) || (h.flags&1U)) && (!(h.flags&okuread::prototype::document_failure_mask) || okuread::prototype::document_failure(h.flags)) && h.words<=h.characters && h.lines<=h.characters,"Reading header invalid.");
        DWORD pid{};GetWindowThreadProcessId(reinterpret_cast<HWND>(h.owner_window),&pid);require(pid==h.owner_pid,"Reading owner unavailable.");
        window.text.resize(h.characters);require(exact(window.text.data(),window.text.size()*okuread::native_snapshot_wire::document_character_bytes),"Reading text truncated.");
        require(valid_document_text(window.text),"Reading text invalid.");
        require(SUCCEEDED(OleInitialize(nullptr)),"Reading accessibility unavailable.");window.apartment=true;return window.run();
    }catch(...){return 2;}
}
