#pragma once
#include "toolbar_layout.hpp"
#include "toolbar_paint.hpp"
#include "preparation_progress.hpp"
#include "isolated_desktop.hpp"
#include <oleacc.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <array>
#include <vector>
#pragma comment(lib,"uxtheme.lib")

namespace okuread::native_ui {
inline constexpr wchar_t preparation_class[]=L"OkuReadPreparation-v1";
inline constexpr UINT preparation_cancel_message=WM_APP+158;
inline constexpr UINT preparation_focus_strip_message=WM_APP+159;
inline constexpr unsigned preparation_status_id=1201,preparation_bar_id=1202,preparation_cancel_id=1203,
    preparation_heading_id=1204,preparation_help_id=1205,preparation_body_id=1206,preparation_count_id=1207,
    preparation_time_id=1208;
inline constexpr wchar_t preparation_cancel_help[]=L"Esc cancels. Refresh continues later. Completed steps are kept. F6 returns to the controls.";
inline constexpr wchar_t preparation_bar_name[]=L"Completed setup steps";

// A modeless, capture-excluded card. It never steals the source application's
// focus. Ctrl+Alt+O (or F6 from the strip) focuses its Cancel button; F6
// returns to the strip, and Escape cancels as well. The stock progress control
// exposes the number of completed components via stock RangeValuePattern; only
// its paint is subclassed so track and bar keep >= 3:1 contrast in Dark, Light
// and High Contrast. No vendor phase name, invented percentage, countdown or
// log is used.
// A long step changes nothing else on the card for minutes, so a row under the
// step count shows the measured time since setup opened (UI council rounds 5
// and 6). It is an ordinary visible line: hidden for the first seconds, then
// counting once a second, and said once at each full minute by raising the
// live-region event on that same line. Its room is kept from the start, so it
// never moves the count or resizes the card, and setup works without it when
// Windows gives no timer.
class PreparationWindow {
public:
    ~PreparationWindow(){close();}
    [[nodiscard]] bool opened() const noexcept{return window_!=nullptr;}
    [[nodiscard]] HWND window() const noexcept{return window_;}
    void update(HWND owner,const ToolbarStyle& style,IAccPropServices* names,LayoutRect work,
                const prototype::PreparationProgress& value){
        value.validate();style_=&style;work_=work;
        if(!window_){
            INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_PROGRESS_CLASS};
            if(!InitCommonControlsEx(&controls))throw std::runtime_error("Preparation progress control unavailable.");
            static const bool registered=[] {
                WNDCLASSEXW type{sizeof(type)};type.lpfnWndProc=procedure;type.hInstance=GetModuleHandleW(nullptr);
                type.lpszClassName=preparation_class;type.hCursor=LoadCursorW(nullptr,IDC_ARROW);
                return RegisterClassExW(&type)!=0;
            }();
            if(!registered)throw std::runtime_error("Preparation window class failed.");
            owner_=owner;
            window_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_CONTROLPARENT,preparation_class,L"OkuRead — one-time setup",
                WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,owner,nullptr,GetModuleHandleW(nullptr),this);
            if(!window_)throw std::runtime_error("Preparation window failed.");
            try{
                DWORD affinity{};
                if(!SetWindowDisplayAffinity(window_,WDA_EXCLUDEFROMCAPTURE) ||
                   !GetWindowDisplayAffinity(window_,&affinity) || affinity!=WDA_EXCLUDEFROMCAPTURE)
                    throw std::runtime_error("Preparation capture exclusion failed.");
                const auto child=[&](HWND parent,const wchar_t* kind,const wchar_t* text,DWORD flags,unsigned id){
                    const auto item=CreateWindowExW(0,kind,text,WS_CHILD|WS_VISIBLE|flags,0,0,1,1,parent,
                        reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);
                    if(!item)throw std::runtime_error("Preparation control failed.");return item;
                };
                // Clip the scrollable instructions independently of the Cancel button.
                body_=child(window_,preparation_class,L"",WS_CLIPCHILDREN,preparation_body_id);
                heading_=child(body_,L"STATIC",L"One-time setup for this GPU",SS_NOPREFIX,preparation_heading_id);
                status_=child(body_,L"STATIC",L"",SS_NOPREFIX,preparation_status_id);
                bar_=child(body_,PROGRESS_CLASSW,preparation_bar_name,PBS_SMOOTH,preparation_bar_id);
                SetWindowSubclass(bar_,progress_procedure,1,reinterpret_cast<DWORD_PTR>(this));
                detail_=child(body_,L"STATIC",L"",SS_NOPREFIX,preparation_count_id);
                // Not shown, and so not in the accessibility tree, until it has text.
                time_=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|SS_NOPREFIX,0,0,1,1,body_,
                    reinterpret_cast<HMENU>(static_cast<UINT_PTR>(preparation_time_id)),GetModuleHandleW(nullptr),nullptr);
                const auto guidance=std::wstring(L"This may take a couple of minutes. Works offline.\r\n")+preparation_cancel_help;
                help_=child(body_,L"STATIC",guidance.c_str(),SS_NOPREFIX,preparation_help_id);
                cancel_=child(window_,L"BUTTON",L"&Cancel",WS_TABSTOP|BS_PUSHBUTTON|BS_MULTILINE,preparation_cancel_id);
                paint_as(cancel_,ControlKind::compact,style);
                if(names){
                    (void)names->SetHwndPropStr(bar_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,PROPID_ACC_NAME,preparation_bar_name);
                    for(const auto property:{PROPID_ACC_DESCRIPTION,HelpText_Property_GUID})
                        (void)names->SetHwndPropStr(cancel_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,preparation_cancel_help);
                    VARIANT live{};live.vt=VT_I4;live.lVal=1;
                    (void)names->SetHwndProp(status_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,LiveSetting_Property_GUID,live);
                    if(time_)(void)names->SetHwndProp(time_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,LiveSetting_Property_GUID,live);
                }
                // The clock is a courtesy: without a timer the card simply has no time row.
                opened_=GetTickCount64();said_minute_=0;
                clock_=time_ && SetTimer(window_,clock_timer,1000,nullptr)!=0;
            }catch(...){close();throw;}
        }
        const auto text=value.description();const bool changed=text!=control_text(status_);
        SetWindowTextW(status_,text.c_str());
        const auto detail=std::to_wstring(value.completed())+L" of "+std::to_wstring(value.components)+L" steps complete";
        SetWindowTextW(detail_,detail.c_str());
        const auto previous=SendMessageW(bar_,PBM_GETPOS,0,0);
        SendMessageW(bar_,PBM_SETRANGE32,0,value.components);
        SendMessageW(bar_,PBM_SETPOS,value.completed(),0);
        repaint();arrange();
        ShowWindow(window_,SW_SHOWNOACTIVATE);
        if(changed){
            NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,status_,OBJID_CLIENT,CHILDID_SELF);
            NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,status_,OBJID_CLIENT,CHILDID_SELF);
        }
        if(previous!=static_cast<LRESULT>(value.completed()))NotifyWinEvent(EVENT_OBJECT_VALUECHANGE,bar_,OBJID_CLIENT,CHILDID_SELF);
    }
    void close() noexcept{
        if(!window_)return;
        const auto window=window_;window_=nullptr;
        DestroyWindow(window);
        if(heading_font_){DeleteObject(heading_font_);heading_font_=nullptr;}
        placed_.clear();offset_=0;positioned_=false;scrolls_=false;clock_=false;
        body_=heading_=status_=bar_=detail_=time_=help_=cancel_=nullptr;
    }
    void focus(){if(window_){ShowWindow(window_,SW_SHOWNORMAL);SetForegroundWindow(window_);SetFocus(cancel_);ensure_cancel_visible();}}
    bool route(MSG& message){
        if(!window_ || (message.hwnd!=window_ && !IsChild(window_,message.hwnd)))return false;
        if(message.message==WM_KEYDOWN && (message.wParam==VK_ESCAPE || message.wParam==VK_RETURN)){
            PostMessageW(owner_,preparation_cancel_message,0,0);return true;
        }
        if(message.message==WM_KEYDOWN && message.wParam==VK_F6){
            PostMessageW(owner_,preparation_focus_strip_message,0,0);return true;
        }
        if(message.message==WM_KEYDOWN && scrolls_ && (message.wParam==VK_UP || message.wParam==VK_DOWN)){
            SendMessageW(window_,WM_VSCROLL,message.wParam==VK_UP?SB_LINEUP:SB_LINEDOWN,0);return true;
        }
        if(!IsDialogMessageW(window_,&message)){TranslateMessage(&message);DispatchMessageW(&message);}return true;
    }
    void repaint(){
        if(!window_)return;
        HFONT next_heading{};
        LOGFONTW lf{};
        if(style_->font && GetObjectW(style_->font,sizeof(lf),&lf)==sizeof(lf)){
            lf.lfWeight=FW_SEMIBOLD;
            next_heading=CreateFontIndirectW(&lf);
        }
        const auto previous_heading=heading_font_;
        heading_font_=next_heading;
        SendMessageW(heading_,WM_SETFONT,reinterpret_cast<WPARAM>(heading_font_?heading_font_:style_->font),FALSE);
        for(const auto item:{status_,detail_,time_,help_,cancel_})if(item)SendMessageW(item,WM_SETFONT,reinterpret_cast<WPARAM>(style_->font),FALSE);
        if(previous_heading)DeleteObject(previous_heading);
        caption_theme(window_,style_->palette);
        SetWindowTheme(bar_,L"",L"");
        SendMessageW(bar_,PBM_SETBKCOLOR,0,colorref(style_->palette.control));
        SendMessageW(bar_,PBM_SETBARCOLOR,0,colorref(style_->palette.accent));
        RedrawWindow(window_,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
    }
    void reflow(){if(window_){repaint();arrange();}}
private:
    static constexpr UINT_PTR clock_timer=2;
    // Private tests add seconds through a window property instead of waiting.
    [[nodiscard]] std::uint64_t elapsed() const noexcept{
        std::uint64_t extra{};
        if(prototype::on_isolated_test_desktop())extra=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.Test.SetupSeconds"));
        return (GetTickCount64()-opened_)/1000+extra;
    }
    // Once a second only this row's text changes. At each full minute the row
    // reads "2 minutes so far" and is said once; the changes in between raise
    // no live-region event.
    void tick(){
        if(!window_ || !clock_)return;
        const auto seconds=elapsed();const auto minute=seconds/60;
        const bool say=minute && minute!=said_minute_;
        const auto text=prototype::setup_time_text(say?minute*60:seconds);
        if(text!=control_text(time_))SetWindowTextW(time_,text.c_str());
        if(!text.empty() && !IsWindowVisible(time_))ShowWindow(time_,SW_SHOWNA);
        if(!say)return;
        said_minute_=minute;
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,time_,OBJID_CLIENT,CHILDID_SELF);
        const auto said=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.App.SetupTimeSaid"));
        SetPropW(owner_,L"OkuRead.App.SetupTimeSaid",reinterpret_cast<HANDLE>(said+1));
    }
    [[nodiscard]] bool square() const noexcept{return scrolls_ || (style_ && style_->palette.high_contrast);}
    void paint_card(HDC dc) const{
        RECT area{};GetClientRect(window_,&area);
        paint_shell(dc,area,*style_,square()?0:18);
        if(scrolls_ && pinned_){
            const int line_h=std::max(1,style_->scale(1));
            const int y=std::clamp(body_top_+page_height_+std::max(1,gap_/2),0,std::max<int>(0,area.bottom-line_h));
            const RECT rule{cancel_box_.x,y,cancel_box_.right(),y+line_h};
            const auto brush=CreateSolidBrush(colorref(style_->palette.high_contrast?style_->palette.border:style_->palette.edge));
            if(brush){FillRect(dc,&rule,brush);DeleteObject(brush);}
        }
    }
    static void paint_progress(HWND bar,HDC target,const ToolbarStyle& style){
        RECT area{};GetClientRect(bar,&area);
        if(area.right<=0 || area.bottom<=0)return;
        const auto dc=CreateCompatibleDC(target);
        const auto bitmap=CreateCompatibleBitmap(target,area.right,area.bottom);
        if(dc && bitmap){
            const auto previous=SelectObject(dc,bitmap);
            const auto& p=style.palette;
            const int border_w=std::max(1,style.scale(1));
            const int radius=p.high_contrast?0:std::min<int>(style.scale(8),area.bottom-area.top);
            FillRect(dc,&area,style.window);
            round_box(dc,area,p.control,p.border,border_w,radius);
            PBRANGE range{};SendMessageW(bar,PBM_GETRANGE,0,reinterpret_cast<LPARAM>(&range));
            const auto pos=static_cast<int>(SendMessageW(bar,PBM_GETPOS,0,0));
            const int span=range.iHigh-range.iLow;
            const int done=std::clamp(pos-range.iLow,0,std::max(0,span));
            if(span>0 && done>0){
                RECT inner{area.left+border_w,area.top+border_w,area.right-border_w,area.bottom-border_w};
                const int inner_w=std::max<int>(0,inner.right-inner.left);
                const int fill_w=std::clamp(MulDiv(inner_w,done,span),std::min(inner_w,style.scale(6)),inner_w);
                if(fill_w>0 && inner.bottom>inner.top){
                    inner.right=inner.left+fill_w;
                    const int inner_r=p.high_contrast?0:std::min<int>(std::max(0,radius-border_w),inner.bottom-inner.top);
                    round_box(dc,inner,p.accent,p.accent,1,inner_r);
                }
            }
            BitBlt(target,0,0,area.right,area.bottom,dc,0,0,SRCCOPY);
            SelectObject(dc,previous);
        }
        if(bitmap)DeleteObject(bitmap);
        if(dc)DeleteDC(dc);
    }
    static LRESULT CALLBACK progress_procedure(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data) noexcept{
        auto* self=reinterpret_cast<PreparationWindow*>(data);
        if(message==WM_NCDESTROY){
            RemoveWindowSubclass(window,progress_procedure,id);
            return DefSubclassProc(window,message,wp,lp);
        }
        if(self && self->style_){
            switch(message){
            case WM_ERASEBKGND:return 1;
            case WM_PAINT:{
                PAINTSTRUCT paint{};const auto dc=BeginPaint(window,&paint);
                paint_progress(window,dc,*self->style_);
                EndPaint(window,&paint);return 0;
            }
            case WM_PRINTCLIENT:
                paint_progress(window,reinterpret_cast<HDC>(wp),*self->style_);return 0;
            case WM_PRINT:
                if(lp&PRF_CLIENT)paint_progress(window,reinterpret_cast<HDC>(wp),*self->style_);return 0;
            default:break;
            }
        }
        const auto result=DefSubclassProc(window,message,wp,lp);
        if(message==PBM_SETPOS || message==PBM_SETRANGE32 || message==PBM_SETRANGE)InvalidateRect(window,nullptr,FALSE);
        return result;
    }
    void arrange(){
        const auto& style=*style_;const auto dc=GetDC(window_);
        int line{};
        {GdiPick font(dc,style.font);line=text_extent(dc,L"M").cy;}
        const int margin=std::min(style.scale(6),std::max(0,work_.width/16));
        const int desired_width=std::max(style.scale(360),line*14);
        int width=std::max(1,std::min(desired_width,work_.width-2*margin));
        int pad=std::min(style.scale(12),width/10),gap=style.scale(6);
        const int scrollbar=GetSystemMetricsForDpi(SM_CXVSCROLL,style.dpi);
        int limit=std::max(1,work_.height-2*margin);
        int cancel_height{};
        const auto measure=[&](int usable_width,bool compact){
            const int content=std::max(1,usable_width-2*pad);
            int y=pad;
            placed_.clear();
            const auto add=[&](HWND item,int h){placed_.push_back({item,{pad,y,content,h}});y+=h+gap;};
            {
                GdiPick head_pick(dc,heading_font_?heading_font_:style.font);
                const int head_line=text_extent(dc,L"M").cy;
                add(heading_,std::max<int>(head_line,text_extent(dc,control_text(heading_),content).cy));
            }
            GdiPick font(dc,style.font);
            add(status_,std::max<int>(line,text_extent(dc,control_text(status_),content).cy));
            add(bar_,compact?style.scale(12):std::max<int>(style.scale(12),line/2));
            add(detail_,std::max<int>(line,text_extent(dc,control_text(detail_),content).cy));
            // Room for the longest time text from the start: the row fills in later
            // without moving the count above it or the help below it.
            if(clock_)add(time_,std::max<int>(line,text_extent(dc,prototype::setup_time_longest(),content).cy));
            add(help_,std::max<int>(line,text_extent(dc,control_text(help_),content).cy));
            cancel_height=std::max<int>(style.scale(34),text_extent(dc,control_text(cancel_),std::max(1,content-2*gap)).cy+style.scale(10));
            return y+cancel_height+pad;
        };
        int natural=measure(width,false);
        bool scroll=natural>limit;
        if(scroll){
            // Constrained work areas (e.g. 225% text in 390x640) use the full
            // work area and tighter spacing so the step count stays whole above Cancel.
            width=std::max(1,std::min(desired_width,work_.width));
            limit=std::max(1,work_.height);
            pad=std::min(style.scale(10),width/12);
            gap=style.scale(5);
            natural=measure(std::max(1,width-scrollbar),true);
            if(natural<=limit){
                scroll=false;
                natural=measure(width,true);
            }
        }
        gap_=gap;
        ReleaseDC(window_,dc);
        scrolls_=scroll;
        const int height=std::min(natural,limit);
        // On a very short work area let the entire card scroll so every line
        // and the complete action can still be brought into the viewport.
        const int footer=cancel_height+pad+gap;
        pinned_=height-footer-pad>=line;
        body_top_=pinned_?pad:0;
        page_height_=pinned_?height-footer-body_top_:height;
        content_height_=pinned_?natural-footer-body_top_:natural;
        cancel_box_={pad,pinned_?height-pad-cancel_height:natural-pad-cancel_height,
            std::max(1,width-(scroll?scrollbar:0)-2*pad),cancel_height};
        SetWindowLongPtrW(window_,GWL_STYLE,(GetWindowLongPtrW(window_,GWL_STYLE)&~WS_VSCROLL)|(scroll?WS_VSCROLL:0));
        RECT anchor{};GetWindowRect(positioned_?window_:owner_,&anchor);
        int left=anchor.left,above=anchor.top;
        if(!positioned_ && IsWindowVisible(owner_)){
            // Open beside the strip, not on it, wherever the work area has room:
            // below, else above, else to its right, else to its left. The strip's
            // status and its Pause, Close and Settings buttons stay in view.
            const int space=style.scale(8);
            if(anchor.bottom+space+height<=work_.y+work_.height)above=anchor.bottom+space;
            else if(anchor.top-space-height>=work_.y)above=anchor.top-space-height;
            else if(anchor.right+space+width<=work_.x+work_.width)left=anchor.right+space;
            else if(anchor.left-space-width>=work_.x)left=anchor.left-space-width;
        }
        const int x=std::clamp<int>(left,work_.x,work_.x+std::max(0,work_.width-width));
        const int top=std::clamp<int>(above,work_.y,work_.y+std::max(0,work_.height-height));
        SetWindowPos(window_,HWND_TOPMOST,x,top,width,height,SWP_NOACTIVATE|SWP_FRAMECHANGED);
        positioned_=true;
        const int dwm_corners=square()?1:2;
        (void)DwmSetWindowAttribute(window_,33,&dwm_corners,sizeof(dwm_corners));
        if(square()){
            SetWindowRgn(window_,nullptr,TRUE);
        }else{
            const int corner=style.scale(18);
            if(const auto shape=CreateRoundRectRgn(0,0,width+1,height+1,corner,corner)){
                if(!SetWindowRgn(window_,shape,TRUE))DeleteObject(shape);
            }
        }
        SCROLLINFO info{sizeof(info),SIF_RANGE|SIF_PAGE};info.nMax=std::max(0,content_height_-1);info.nPage=static_cast<UINT>(page_height_);
        SetScrollInfo(window_,SB_VERT,&info,TRUE);
        scroll_to(offset_);
    }
    void scroll_to(int value){
        offset_=std::clamp(value,0,std::max(0,content_height_-page_height_));
        SetScrollPos(window_,SB_VERT,offset_,TRUE);
        const int button_y=cancel_box_.y-(pinned_?0:offset_);
        // Even in the whole-card fallback, the body ends before the button.
        const int visible=std::clamp(button_y-body_top_,0,page_height_);
        SetWindowPos(body_,HWND_TOP,cancel_box_.x,body_top_,cancel_box_.width,visible,SWP_NOACTIVATE);
        for(const auto& [item,box]:placed_)MoveWindow(item,0,box.y-body_top_-offset_,box.width,box.height,TRUE);
        MoveWindow(cancel_,cancel_box_.x,button_y,cancel_box_.width,cancel_box_.height,TRUE);
        InvalidateRect(body_,nullptr,TRUE);
        InvalidateRect(window_,nullptr,TRUE);
    }
    void ensure_cancel_visible(){
        if(!pinned_)scroll_to(cancel_box_.bottom()-page_height_);
    }
    static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wp,LPARAM lp) noexcept{
        auto* self=reinterpret_cast<PreparationWindow*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){self=static_cast<PreparationWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self && GetDlgCtrlID(window)==preparation_body_id){
            const auto parent=GetParent(window);
            if(message==WM_NCHITTEST)return HTTRANSPARENT;
            if(message==WM_CTLCOLORSTATIC)return SendMessageW(parent,message,wp,lp);
            if(message==WM_ERASEBKGND || message==WM_PRINTCLIENT){
                RECT area{};GetClientRect(window,&area);
                const auto brush=reinterpret_cast<HBRUSH>(SendMessageW(parent,WM_CTLCOLORSTATIC,wp,reinterpret_cast<LPARAM>(window)));
                if(brush)FillRect(reinterpret_cast<HDC>(wp),&area,brush);
                return 1;
            }
        }
        if(!self || self->window_!=window)return DefWindowProcW(window,message,wp,lp);
        if(message==WM_TIMER && wp==clock_timer){
            // A failing clock stops itself; it never cancels setup.
            try{self->tick();}catch(...){KillTimer(window,clock_timer);self->clock_=false;if(self->time_)ShowWindow(self->time_,SW_HIDE);}
            return 0;
        }
        try{
            switch(message){
            case WM_COMMAND:if(LOWORD(wp)==preparation_cancel_id)PostMessageW(self->owner_,preparation_cancel_message,0,0);return 0;
            case WM_CLOSE:PostMessageW(self->owner_,preparation_cancel_message,0,0);return 0;
            case WM_ACTIVATE:if(LOWORD(wp)!=WA_INACTIVE)SetFocus(self->cancel_);return 0;
            case toolbar_focus_message:self->ensure_cancel_visible();return 0;
            case WM_CTLCOLORSTATIC:
                SetTextColor(reinterpret_cast<HDC>(wp),colorref(reinterpret_cast<HWND>(lp)==self->help_?self->style_->palette.muted:self->style_->palette.text));
                SetBkColor(reinterpret_cast<HDC>(wp),colorref(self->style_->palette.window));return reinterpret_cast<LRESULT>(self->style_->window);
            case WM_ERASEBKGND:self->paint_card(reinterpret_cast<HDC>(wp));return 1;
            case WM_PAINT:{PAINTSTRUCT paint{};const auto dc=BeginPaint(window,&paint);self->paint_card(dc);EndPaint(window,&paint);return 0;}
            case WM_PRINTCLIENT:self->paint_card(reinterpret_cast<HDC>(wp));return 0;
            case WM_NCHITTEST:{const auto hit=DefWindowProcW(window,message,wp,lp);RECT frame{};GetWindowRect(window,&frame);return hit==HTCLIENT && GET_Y_LPARAM(lp)<frame.top+self->style_->scale(28)?HTCAPTION:hit;}
            case WM_VSCROLL:{
                SCROLLINFO info{sizeof(info),SIF_ALL};GetScrollInfo(window,SB_VERT,&info);
                int next=self->offset_;
                switch(LOWORD(wp)){
                case SB_LINEUP:next-=self->style_->scale(24);break;
                case SB_LINEDOWN:next+=self->style_->scale(24);break;
                case SB_TOP:next=0;break;
                case SB_BOTTOM:next=self->content_height_;break;
                case SB_PAGEUP:next-=self->page_height_;break;
                case SB_PAGEDOWN:next+=self->page_height_;break;
                case SB_THUMBPOSITION:case SB_THUMBTRACK:next=info.nTrackPos;break;
                default:break;
                }
                self->scroll_to(next);return 0;
            }
            case WM_MOUSEWHEEL:self->scroll_to(self->offset_-GET_WHEEL_DELTA_WPARAM(wp)*self->style_->scale(48)/WHEEL_DELTA);return 0;
            }
        }catch(...){PostMessageW(self->owner_,preparation_cancel_message,0,0);}
        return DefWindowProcW(window,message,wp,lp);
    }
    HWND window_{},owner_{},body_{},heading_{},status_{},bar_{},detail_{},time_{},help_{},cancel_{};
    std::uint64_t opened_{},said_minute_{};bool clock_{};
    HFONT heading_font_{};
    const ToolbarStyle* style_{};LayoutRect work_;
    std::vector<std::pair<HWND,LayoutRect>> placed_;LayoutRect cancel_box_{};int content_height_{},page_height_{},body_top_{},offset_{},gap_{};bool positioned_{},pinned_{},scrolls_{};
};
} // namespace okuread::native_ui
