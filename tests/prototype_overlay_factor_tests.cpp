// Generated-only factor experiment for source-positioned accessible text.
// Factors: content (one word / several words on one line / several lines),
// presentation (opaque, per-pixel alpha, window region, whole-window opacity,
// click-through), provider boundary (Qt child Document, Qt top-level
// Document, system RichEdit, the production Canvas). An out-of-process UIA
// client (overlay_factor_client.cpp) checks each cell. It runs only on a
// private OkuReadTest-* desktop; it refuses before Qt anywhere else. Pixels
// stay in memory; no input, capture, settings, Magnifier or saved text.
#include <windows.h>
#include <richedit.h>
#include <commctrl.h>
#include "overlay_canvas.hpp"
#include "isolated_desktop.hpp"
#include <QAccessible>
#include <QAccessibleObject>
#include <QAccessibleWidget>
#include <QApplication>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

int overlay_factor_client(unsigned long fixture);

namespace {
using namespace okuread::prototype;
enum class Provider { qt_child,qt_flat,richedit,canvas };
enum class Look { opaque,alpha,region,opacity,clickthrough,focused };
const char* provider_name(Provider p) { switch(p) { case Provider::qt_child:return "qt_child_document";case Provider::qt_flat:return "qt_toplevel_document";case Provider::richedit:return "system_richedit";default:return "production_canvas"; } }
const char* look_name(Provider p,Look l) {
    switch(l) { case Look::opaque:return "opaque";case Look::alpha:return p==Provider::richedit?"colorkey":"per_pixel_alpha";case Look::region:return "window_region";case Look::opacity:return "whole_window_opacity";case Look::focused:return "activated_focused";default:return "click_through"; }
}
struct Content { const char* name;QStringList lines; };
const Content contents[]={{"word",{QStringLiteral("Alpha")}},{"line",{QStringLiteral("Bravo Charlie Delta")}},{"block",{QStringLiteral("Echo Foxtrot"),QStringLiteral("Golf Hotel"),QStringLiteral("India Juliet")}}};
constexpr int margin=16,pad=4;

struct Cell {
    QStringList documents;std::vector<QPoint> points;std::vector<int> point_documents;QPoint gap;
    virtual ~Cell()=default;virtual HWND window() const=0;virtual unsigned paints() const=0;virtual void close()=0;
};

// ---- Qt source-positioned cluster window --------------------------------
class ClusterWindow;
struct ChildObject final:QObject { QPointer<ClusterWindow> owner; };
class ClusterWindow final:public QWidget {
public:
    QStringList lines;QString text;QVector<QRectF> boxes,plates;QFont font;bool translucent{},clickthrough{},live{true},selected{};
    int cursor{},selection_begin{},selection_end{};unsigned paint_count{};ChildObject child;QAccessible::Id root_id{},child_id{};
    ClusterWindow(const QStringList& text_lines,Look look,bool flat);
    ~ClusterWindow() override { live=false;if(child_id)QAccessible::deleteAccessibleInterface(child_id);if(root_id)QAccessible::deleteAccessibleInterface(root_id); }
    QRect global_box(int i) const { return QRectF(QPointF(mapToGlobal(QPoint(0,0)))+boxes[i].topLeft(),boxes[i].size()).toAlignedRect(); }
    QRect plates_global() const { QRectF all;for(const auto& p:plates)all|=p;return all.translated(QPointF(mapToGlobal(QPoint(0,0)))).toAlignedRect(); }
    bool on_plate(const QPoint& global) const { const auto local=QPointF(global-mapToGlobal(QPoint(0,0)));return std::any_of(plates.begin(),plates.end(),[&](const QRectF& p) { return p.contains(local); }); }
protected:
    void paintEvent(QPaintEvent*) override {
        ++paint_count;QPainter painter(this);
        if(translucent) { painter.setCompositionMode(QPainter::CompositionMode_Source);painter.fillRect(rect(),Qt::transparent);painter.setCompositionMode(QPainter::CompositionMode_SourceOver); }
        else painter.fillRect(rect(),QColor(255,255,255));
        for(const auto& plate:plates)painter.fillRect(plate,QColor(255,250,205));
        painter.setFont(font);painter.setPen(Qt::black);const QFontMetricsF metrics(font);
        for(int l=0;l<lines.size();++l)painter.drawText(QPointF(plates[l].left()+pad,plates[l].top()+pad+metrics.ascent()),lines[l]);
    }
    bool nativeEvent(const QByteArray&,void* native,qintptr* result) override {
        const auto* message=static_cast<MSG*>(native);
        if(message->message==WM_MOUSEACTIVATE) { *result=MA_NOACTIVATE;return true; }
        if(clickthrough && message->message==WM_NCHITTEST) { *result=HTTRANSPARENT;return true; }return false;
    }
};
// Text model shared by the child Document and the top-level Document control.
class ClusterText:public QAccessibleTextInterface {
public:
    virtual ClusterWindow* cluster() const=0;virtual QObject* source() const=0;
    bool ready() const { const auto* c=cluster();return c && c->live; }
    int characterCount() const override { return ready()?static_cast<int>(cluster()->text.size()):0; }
    QString text(int begin,int end) const override { if(end==-1)end=characterCount();return ready() && begin>=0 && end>=begin && end<=characterCount()?cluster()->text.mid(begin,end-begin):QString{}; }
    QRect characterRect(int offset) const override { return ready() && offset>=0 && offset<characterCount()?cluster()->global_box(offset):QRect{}; }
    int offsetAtPoint(const QPoint& point) const override {
        double distance=std::numeric_limits<double>::max();int found=-1;
        for(int i=0;i<characterCount();++i) { const auto box=characterRect(i);if(box.contains(point))return i;if(box.isEmpty())continue;const auto delta=point-box.center();const auto d=double(delta.x())*delta.x()+double(delta.y())*delta.y();if(d<distance) { distance=d;found=i; } }return found;
    }
    void selection(int index,int* begin,int* end) const override { *begin=*end=-1;if(ready() && index==0 && cluster()->selected) { *begin=cluster()->selection_begin;*end=cluster()->selection_end; } }
    int selectionCount() const override { return ready() && cluster()->selected?1:0; }
    void addSelection(int begin,int end) override { setSelection(0,begin,end); }
    void removeSelection(int index) override { if(ready() && index==0 && cluster()->selected) { cluster()->selected=false;QAccessibleTextSelectionEvent event(source(),-1,-1);QAccessible::updateAccessibility(&event); } }
    void setSelection(int index,int begin,int end) override {
        if(!ready() || index!=0)return;begin=std::clamp(begin,0,characterCount());end=std::clamp(end,0,characterCount());if(begin>end)std::swap(begin,end);
        auto* c=cluster();c->selected=begin<end;c->selection_begin=begin;c->selection_end=end;c->cursor=end;QAccessibleTextSelectionEvent event(source(),begin,end);QAccessible::updateAccessibility(&event);
    }
    int cursorPosition() const override { return ready()?cluster()->cursor:0; }
    void setCursorPosition(int position) override { if(!ready())return;auto* c=cluster();c->cursor=std::clamp(position,0,characterCount());c->selected=false;QAccessibleTextCursorEvent event(source(),c->cursor);QAccessible::updateAccessibility(&event); }
    void scrollToSubstring(int,int) override { }
    QString attributes(int offset,int* begin,int* end) const override { if(offset<0 || offset>=characterCount()) { *begin=*end=-1;return {}; }*begin=0;*end=characterCount();return QStringLiteral("read-only:true;"); }
};
class ChildDocument final:public QAccessibleObject,public ClusterText {
public:
    explicit ChildDocument(ChildObject* object):QAccessibleObject(object) { }
    ClusterWindow* cluster() const override { auto* o=static_cast<ChildObject*>(object());return o?o->owner.data():nullptr; }
    QObject* source() const override { return object(); }
    bool isValid() const override { return ready(); }
    QAccessibleInterface* parent() const override { return ready()?QAccessible::queryAccessibleInterface(cluster()):nullptr; }
    QAccessibleInterface* child(int) const override { return nullptr; }
    int childCount() const override { return 0; }
    int indexOfChild(const QAccessibleInterface*) const override { return -1; }
    QWindow* window() const override { return ready()?cluster()->windowHandle():nullptr; }
    QAccessible::Role role() const override { return QAccessible::Document; }
    QAccessible::State state() const override { QAccessible::State s;s.invalid=!ready();s.readOnly=true;s.selectableText=true;s.invisible=!ready() || !cluster()->isVisible();return s; }
    QRect rect() const override { return ready()?cluster()->plates_global():QRect{}; }
    void* interface_cast(QAccessible::InterfaceType type) override { return type==QAccessible::TextInterface?static_cast<QAccessibleTextInterface*>(this):QAccessibleObject::interface_cast(type); }
    using ClusterText::text;
    QString text(QAccessible::Text type) const override { if(!ready())return {};if(type==QAccessible::Name)return QStringLiteral("Generated factor cluster");return type==QAccessible::Value?cluster()->text:QString{}; }
};
class ClusterRoot final:public QAccessibleWidget {
public:
    explicit ClusterRoot(ClusterWindow* window):QAccessibleWidget(window,QAccessible::Window) { }
    ClusterWindow* cluster() const { return static_cast<ClusterWindow*>(widget()); }
    bool isValid() const override { return QAccessibleWidget::isValid() && cluster() && cluster()->live; }
    int childCount() const override { return isValid()?1:0; }
    QAccessibleInterface* child(int index) const override { return isValid() && index==0?QAccessible::accessibleInterface(cluster()->child_id):nullptr; }
    int indexOfChild(const QAccessibleInterface* item) const override { return item && item==child(0)?0:-1; }
    QAccessibleInterface* childAt(int x,int y) const override { return isValid() && cluster()->on_plate(QPoint(x,y))?child(0):nullptr; }
    QAccessible::State state() const override { auto s=QAccessibleWidget::state();s.focusable=false;return s; }
};
// Provider-boundary negative control: the top-level object itself claims the
// Document role (decision record R04 reports Qt maps it to Window).
class FlatRoot final:public QAccessibleWidget,public ClusterText {
public:
    explicit FlatRoot(ClusterWindow* window):QAccessibleWidget(window,QAccessible::Document) { }
    ClusterWindow* cluster() const override { return static_cast<ClusterWindow*>(widget()); }
    QObject* source() const override { return object(); }
    bool isValid() const override { return QAccessibleWidget::isValid() && ready(); }
    void* interface_cast(QAccessible::InterfaceType type) override { return type==QAccessible::TextInterface?static_cast<QAccessibleTextInterface*>(this):QAccessibleWidget::interface_cast(type); }
    using ClusterText::text;
    QString text(QAccessible::Text type) const override { return type==QAccessible::Value && ready()?cluster()->text:QAccessibleWidget::text(type); }
    QAccessible::State state() const override { auto s=QAccessibleWidget::state();s.readOnly=true;s.selectableText=true;s.focusable=false;return s; }
};
Qt::WindowFlags cluster_flags(Look look) {
    Qt::WindowFlags flags=Qt::Tool|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|Qt::WindowDoesNotAcceptFocus;
    if(look==Look::clickthrough)flags|=Qt::WindowTransparentForInput;return flags;
}
ClusterWindow::ClusterWindow(const QStringList& text_lines,Look look,bool flat):QWidget(nullptr,cluster_flags(look)),lines(text_lines) {
    clickthrough=look==Look::clickthrough;translucent=look==Look::alpha || clickthrough;
    setAttribute(Qt::WA_ShowWithoutActivating);setFocusPolicy(Qt::NoFocus);if(translucent)setAttribute(Qt::WA_TranslucentBackground);if(clickthrough)setAttribute(Qt::WA_TransparentForMouseEvents);
    font.setFamily(QStringLiteral("Segoe UI"));font.setPixelSize(20);const QFontMetricsF metrics(font);const qreal step=metrics.height()+2*pad+8;
    for(int l=0;l<lines.size();++l) {
        const auto& line=lines[l];const qreal x0=margin+pad,y0=margin+pad+l*step;
        // Line separator: zero-width caret anchored after the previous run.
        if(l) { const auto previous=boxes.back();text+=QChar('\n');boxes.push_back(QRectF(previous.right(),previous.top(),0,previous.height())); }
        for(int k=0;k<line.size();++k) { const auto a=metrics.horizontalAdvance(line.left(k)),b=metrics.horizontalAdvance(line.left(k+1));text+=line[k];boxes.push_back(QRectF(x0+a,y0,b-a,metrics.height())); }
        plates.push_back(QRectF(x0-pad,y0-pad,metrics.horizontalAdvance(line)+2*pad,metrics.height()+2*pad));
    }
    QRectF all;for(const auto& p:plates)all|=p;resize(static_cast<int>(std::ceil(all.right()+margin)),static_cast<int>(std::ceil(all.bottom()+margin)));
    if(look==Look::region) { QRegion region;for(const auto& p:plates)region|=QRegion(p.toAlignedRect());setMask(region); }
    if(look==Look::opacity)setWindowOpacity(0.85);
    if(auto* existing=QAccessible::queryAccessibleInterface(this))QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(existing));
    root_id=QAccessible::registerAccessibleInterface(flat?static_cast<QAccessibleInterface*>(new FlatRoot(this)):new ClusterRoot(this));
    if(!flat) { child.owner=this;child_id=QAccessible::registerAccessibleInterface(new ChildDocument(&child)); }
}
struct QtCell final:Cell {
    std::unique_ptr<ClusterWindow> widget;
    QtCell(const Content& content,Look look,bool flat,QPoint origin) {
        widget=std::make_unique<ClusterWindow>(content.lines,look,flat);widget->move(origin);widget->show();
        documents={content.lines.join(QChar('|'))};
        RECT r{};GetWindowRect(window(),&r);const auto ratio=widget->devicePixelRatioF();
        const auto physical=[&](QPointF local) { return QPoint(r.left+static_cast<int>(std::lround(local.x()*ratio)),r.top+static_cast<int>(std::lround(local.y()*ratio))); };
        for(int begin=0;begin<widget->text.size();) {
            int end=begin;while(end<widget->text.size() && widget->text[end]!=QChar(' ') && widget->text[end]!=QChar('\n'))++end;
            QRectF word;for(int i=begin;i<end;++i)word|=widget->boxes[i];points.push_back(physical(word.center()));point_documents.push_back(0);begin=end+1;
        }
        gap=physical(QPointF(4,4));
    }
    HWND window() const override { return reinterpret_cast<HWND>(widget->winId()); }
    unsigned paints() const override { return widget->paint_count; }
    void close() override { widget->hide();widget.reset(); }
};
// ---- Production Canvas ----------------------------------------------------
struct CanvasCell final:Cell {
    std::unique_ptr<Canvas> canvas;bool prepared{},placed{};
    CanvasCell(const Content& content,bool hittable,QPoint physical_origin) {
        canvas=std::make_unique<Canvas>();unsigned line_count{};
        for(int l=0;l<content.lines.size();++l) {
            const auto parts=content.lines[l].split(QChar(' '));
            for(int k=0;k<parts.size();++k) { SnapshotWord word;word.text=parts[k];word.line=static_cast<unsigned>(l);const float x=12+150.F*k,y=12+50.F*l;word.quad={x,y,x+120,y,x+120,y+32,x,y+32};word.confidence=.99F;word.ink_fitted=true;word.has_colors=true;word.colors={Qt::black,QColor(0,230,180)};canvas->page.words.push_back(std::move(word));
                points.push_back(physical_origin+QPoint(static_cast<int>(x)+60,static_cast<int>(y)+16));point_documents.push_back(l); }
            documents.push_back(content.lines[l]);++line_count;
        }
        int widest{};for(const auto& line:content.lines)widest=std::max(widest,static_cast<int>(line.split(QChar(' ')).size()));
        canvas->page.desktop={physical_origin.x(),physical_origin.y(),24+150*widest,24+50*static_cast<int>(line_count)};
        canvas->reading_target=hittable;prepared=canvas->prepare();
        placed=prepared && canvas->position_native();if(placed) { canvas->show();placed=canvas->position_native(); }
        // Test-only: allow in-memory PrintWindow of this generated canvas.
        if(placed)SetWindowDisplayAffinity(window(),WDA_NONE);
        gap=physical_origin+QPoint(4,4);
    }
    HWND window() const override { return reinterpret_cast<HWND>(canvas->winId()); }
    unsigned paints() const override { return canvas->presentation().paint_events; }
    void close() override { canvas->hide();canvas.reset(); }
};
// ---- System RichEdit ------------------------------------------------------
LRESULT CALLBACK count_paint(HWND window,UINT message,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    if(message==WM_PAINT)++*reinterpret_cast<unsigned*>(data);
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    return DefSubclassProc(window,message,w,l);
}
struct RichCell final:Cell {
    HWND handle{};std::unique_ptr<unsigned> paint_count=std::make_unique<unsigned>(0);
    RichCell(const Content& content,Look look,QPoint origin) {
        // Focus positive control only: an activatable window on the private desktop.
        DWORD ex=WS_EX_TOPMOST|WS_EX_TOOLWINDOW|(look==Look::focused?0:WS_EX_NOACTIVATE);if(look==Look::alpha || look==Look::opacity || look==Look::clickthrough)ex|=WS_EX_LAYERED;if(look==Look::clickthrough)ex|=WS_EX_TRANSPARENT;
        handle=CreateWindowExW(ex,MSFTEDIT_CLASS,L"",WS_POPUP|ES_MULTILINE|ES_READONLY,origin.x(),origin.y(),1200,400,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!handle)return;
        SetWindowSubclass(handle,count_paint,1,reinterpret_cast<DWORD_PTR>(paint_count.get()));
        const COLORREF key=RGB(255,0,255),plate=RGB(255,250,205);
        SendMessageW(handle,EM_SETBKGNDCOLOR,0,look==Look::alpha?key:plate);SendMessageW(handle,EM_SETTARGETDEVICE,0,1);
        CHARFORMAT2W format{};format.cbSize=sizeof(format);format.dwMask=CFM_FACE|CFM_SIZE|CFM_COLOR;format.yHeight=300;format.crTextColor=RGB(0,0,0);wcscpy_s(format.szFaceName,L"Segoe UI");
        SendMessageW(handle,EM_SETCHARFORMAT,SCF_DEFAULT,reinterpret_cast<LPARAM>(&format));
        const auto joined=content.lines.join(QChar('\r')).toStdWString();SETTEXTEX set{ST_DEFAULT,1200};SendMessageW(handle,EM_SETTEXTEX,reinterpret_cast<WPARAM>(&set),reinterpret_cast<LPARAM>(joined.c_str()));
        SendMessageW(handle,EM_SETCHARFORMAT,SCF_ALL,reinterpret_cast<LPARAM>(&format));
        RECT inset{margin+pad,margin+pad,1200-margin-pad,400-margin-pad};SendMessageW(handle,EM_SETRECT,0,reinterpret_cast<LPARAM>(&inset));
        const auto position=[&](int index) { POINTL p{};SendMessageW(handle,EM_POSFROMCHAR,reinterpret_cast<WPARAM>(&p),index);return QPoint(p.x,p.y); };
        const int line_count=static_cast<int>(content.lines.size());std::vector<QRect> lines;
        const int second=line_count>1?static_cast<int>(SendMessageW(handle,EM_LINEINDEX,1,0)):-1;
        const int height=second>0?position(second).y()-position(0).y():30;
        int right{};
        for(int l=0;l<line_count;++l) {
            const int begin=static_cast<int>(SendMessageW(handle,EM_LINEINDEX,l,0)),length=static_cast<int>(SendMessageW(handle,EM_LINELENGTH,begin,0));
            const auto start=position(begin),finish=position(begin+length);lines.push_back(QRect(start.x()-pad,start.y()-pad,finish.x()-start.x()+2*pad,height+2*pad));right=std::max(right,finish.x());
            const auto parts=content.lines[l].split(QChar(' '));int offset=begin;
            for(const auto& part:parts) { const auto a=position(offset),b=position(offset+static_cast<int>(part.size()));points.push_back(QPoint((a.x()+b.x())/2,a.y()+height/2));point_documents.push_back(0);offset+=static_cast<int>(part.size())+1; }
        }
        const int width=right+margin+pad,bottom=lines.back().bottom()+1+margin;SetWindowPos(handle,HWND_TOPMOST,origin.x(),origin.y(),width,bottom,SWP_NOACTIVATE);
        RECT format_rect{margin+pad,margin+pad,width,bottom};SendMessageW(handle,EM_SETRECT,0,reinterpret_cast<LPARAM>(&format_rect));
        if(look==Look::region) { const auto region=CreateRectRgn(0,0,0,0);for(const auto& r:lines) { const auto piece=CreateRectRgn(r.left(),r.top(),r.right()+1,r.bottom()+1);CombineRgn(region,region,piece,RGN_OR);DeleteObject(piece); }SetWindowRgn(handle,region,TRUE); }
        if(look==Look::alpha)SetLayeredWindowAttributes(handle,key,0,LWA_COLORKEY);
        if(look==Look::opacity)SetLayeredWindowAttributes(handle,0,217,LWA_ALPHA);
        if(look==Look::clickthrough)SetLayeredWindowAttributes(handle,0,255,LWA_ALPHA);
        if(look==Look::focused) { ShowWindow(handle,SW_SHOW);SetForegroundWindow(handle);SetFocus(handle); }
        else ShowWindow(handle,SW_SHOWNOACTIVATE);
        for(auto& p:points) { POINT s{p.x(),p.y()};ClientToScreen(handle,&s);p=QPoint(s.x,s.y); }
        POINT g{4,4};ClientToScreen(handle,&g);gap=QPoint(g.x,g.y);
        documents={content.lines.join(QChar('|'))};
    }
    ~RichCell() override { if(handle)DestroyWindow(handle); }
    HWND window() const override { return handle; }
    unsigned paints() const override { return *paint_count; }
    void close() override { if(handle) { RemoveWindowSubclass(handle,count_paint,1);DestroyWindow(handle);handle=nullptr; } }
};
// PrintWindow renders our own window into memory only; nothing is saved.
long long memory_ink(HWND window) {
    RECT r{};if(!GetWindowRect(window,&r))return -1;const int w=r.right-r.left,h=r.bottom-r.top;if(w<=0 || h<=0)return -1;
    BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};void* bits{};const auto screen=GetDC(nullptr);const auto dc=CreateCompatibleDC(screen);const auto bitmap=CreateDIBSection(screen,&info,DIB_RGB_COLORS,&bits,nullptr,0);ReleaseDC(nullptr,screen);
    long long ink=-1;
    if(dc && bitmap) { const auto old=SelectObject(dc,bitmap);if(PrintWindow(window,dc,PW_RENDERFULLCONTENT)) { GdiFlush();ink=0;const auto* p=static_cast<const unsigned char*>(bits);for(int i=0;i<w*h;++i)ink+=p[4*i]<96 && p[4*i+1]<96 && p[4*i+2]<96 && (p[4*i]|p[4*i+1]|p[4*i+2])!=0; }SelectObject(dc,old); }
    if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);return ink;
}
LRESULT CALLBACK source_procedure(HWND window,UINT message,WPARAM w,LPARAM l) { if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;return DefWindowProcW(window,message,w,l); }
struct Spec { Provider provider;Look look;int content;bool wrong{}; };
}

int main(int argc,char** argv) {
    if(!on_isolated_test_desktop())return 77;
    if(argc==3 && std::string_view(argv[1])=="--client")return overlay_factor_client(std::stoul(argv[2]));
    if(argc!=1)return 2;
    qputenv("QT_QPA_PLATFORM","windows");QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    if(!LoadLibraryW(L"Msftedit.dll"))return 1;
    const auto job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return 1;
    // Generated source window beneath every cell; it receives pass-through hits.
    WNDCLASSW type{};type.lpfnWndProc=source_procedure;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OkuReadFactorSource";type.hbrBackground=static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH));RegisterClassW(&type);
    MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor);const QPoint base(monitor.rcWork.left+60,monitor.rcWork.top+60);
    const auto source=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,type.lpszClassName,L"",WS_POPUP,base.x(),base.y(),900,500,nullptr,nullptr,type.hInstance,nullptr);
    if(!source)return 1;SetPropW(source,L"OkuReadFactor.Source",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId())));ShowWindow(source,SW_SHOWNOACTIVATE);
    const QPoint origin=base+QPoint(40,40);
    std::vector<Spec> specs;
    for(int c=0;c<3;++c) {
        for(const auto look:{Look::opaque,Look::alpha,Look::region,Look::opacity,Look::clickthrough})specs.push_back({Provider::qt_child,look,c});
        specs.push_back({Provider::qt_flat,Look::opaque,c});
        for(const auto look:{Look::opaque,Look::alpha,Look::region,Look::opacity,Look::clickthrough})specs.push_back({Provider::richedit,look,c});
        specs.push_back({Provider::canvas,Look::alpha,c});specs.push_back({Provider::canvas,Look::clickthrough,c});
    }
    specs.push_back({Provider::richedit,Look::focused,1});
    // Oracle negative controls: the client receives a deliberately wrong text.
    specs.push_back({Provider::richedit,Look::opaque,1,true});specs.push_back({Provider::qt_child,Look::opaque,1,true});

    QProcess client;client.setProgram(QCoreApplication::applicationFilePath());client.setArguments({QStringLiteral("--client"),QString::number(GetCurrentProcessId())});
    client.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });
    QObject::connect(&client,&QProcess::started,&app,[&] { const auto p=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(client.processId()));const bool ok=p && AssignProcessToJobObject(job,p);if(p)CloseHandle(p);if(!ok)app.exit(3); });
    std::vector<QJsonObject> results;size_t index{};std::unique_ptr<Cell> cell;QJsonObject fixture;QByteArray buffer;QElapsedTimer timer;bool protocol_error=false;
    std::function<void()> start_cell;
    const auto send=[&](const QByteArray& line) { client.write(line+'\n'); };
    start_cell=[&] {
        if(index>=specs.size()) { send("QUIT");return; }
        const auto& spec=specs[index];const auto& content=contents[spec.content];timer.restart();
        if(spec.provider==Provider::richedit)cell=std::make_unique<RichCell>(content,spec.look,origin);
        else if(spec.provider==Provider::canvas)cell=std::make_unique<CanvasCell>(content,spec.look!=Look::clickthrough,origin);
        else cell=std::make_unique<QtCell>(content,spec.look,spec.provider==Provider::qt_flat,origin);
        const auto create_ms=timer.nsecsElapsed()/1e6;
        if(!cell->window()) { protocol_error=true;app.exit(4);return; }
        SetPropW(cell->window(),L"OkuReadFactor.Cell",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId())));
        QTimer::singleShot(200,&app,[&,create_ms] {
            const auto& s=specs[index];
            fixture=QJsonObject{{QStringLiteral("provider"),provider_name(s.provider)},{QStringLiteral("presentation"),look_name(s.provider,s.look)},{QStringLiteral("content"),contents[s.content].name},
                {QStringLiteral("oracle_negative"),s.wrong},{QStringLiteral("create_ms"),create_ms},{QStringLiteral("paints"),static_cast<int>(cell->paints())},{QStringLiteral("memory_ink_pixels"),static_cast<double>(memory_ink(cell->window()))},
                {QStringLiteral("layered"),(GetWindowLongPtrW(cell->window(),GWL_EXSTYLE)&WS_EX_LAYERED)!=0},{QStringLiteral("ex_transparent"),(GetWindowLongPtrW(cell->window(),GWL_EXSTYLE)&WS_EX_TRANSPARENT)!=0}};
            if(auto* c=dynamic_cast<CanvasCell*>(cell.get()))fixture.insert(QStringLiteral("canvas_prepared_placed"),c->prepared && c->placed);
            auto documents=cell->documents.join(QChar('#')).toUtf8();if(s.wrong)documents.back()='X';
            QByteArray points;for(size_t i=0;i<cell->points.size();++i)points+=QByteArray::number(cell->points[i].x())+','+QByteArray::number(cell->points[i].y())+','+QByteArray::number(cell->point_documents[i])+(i+1<cell->points.size()?";":"");
            send("CELL\t"+QByteArray::number(static_cast<qulonglong>(index))+'\t'+QByteArray::number(static_cast<qulonglong>(reinterpret_cast<std::uintptr_t>(cell->window())))+'\t'+QByteArray::number(static_cast<qulonglong>(reinterpret_cast<std::uintptr_t>(source)))+'\t'+
                QByteArray::number(cell->gap.x())+'\t'+QByteArray::number(cell->gap.y())+'\t'+documents+'\t'+points);
        });
    };
    QObject::connect(&client,&QProcess::readyReadStandardOutput,&app,[&] {
        buffer+=client.readAllStandardOutput();
        for(qsizetype end;(end=buffer.indexOf('\n'))>=0;) {
            const auto line=buffer.left(end).trimmed();buffer.remove(0,end+1);
            if(line=="READY")start_cell();
            else if(line.startsWith("HELD\t")) { QElapsedTimer closing;closing.start();cell->close();fixture.insert(QStringLiteral("close_ms"),closing.nsecsElapsed()/1e6);QTimer::singleShot(100,&app,[&] { send("CLOSED\t"+QByteArray::number(static_cast<qulonglong>(index))); }); }
            else if(line.startsWith("RESULT\t")) {
                const auto parsed=QJsonDocument::fromJson(line.mid(7));if(!parsed.isObject()) { protocol_error=true;app.exit(5);return; }
                auto combined=fixture;combined.insert(QStringLiteral("event"),QStringLiteral("factor_cell"));combined.insert(QStringLiteral("uia"),parsed.object());
                std::printf("%s\n",QJsonDocument(combined).toJson(QJsonDocument::Compact).constData());std::fflush(stdout);
                results.push_back(combined);cell.reset();++index;QTimer::singleShot(0,&app,start_cell);
            } else { protocol_error=true;app.exit(6);return; }
        }
    });
    QObject::connect(&client,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&app,[&](int code,QProcess::ExitStatus) { app.exit(index>=specs.size() && code==0?0:7); });
    QTimer::singleShot(150000,&app,[&] { std::printf("{\"event\":\"factor_watchdog\"}\n");app.exit(124); });
    client.start();const int loop=app.exec();
    if(client.state()!=QProcess::NotRunning) { client.kill();client.waitForFinished(2000); }
    cell.reset();

    // Lifetime/performance of many source-positioned windows (no UIA client).
    const auto objects=[] { return std::pair<DWORD,DWORD>(GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS),GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS)); };
    QJsonObject scale{{QStringLiteral("event"),QStringLiteral("factor_scale")},{QStringLiteral("windows"),200}};
    for(const bool rich:{false,true}) {
        const auto before=objects();QElapsedTimer t;t.start();std::vector<std::unique_ptr<Cell>> many;
        for(int i=0;i<200;++i) { const QPoint at=base+QPoint(70*(i%12),20*(i/12));if(rich)many.push_back(std::make_unique<RichCell>(contents[0],Look::opaque,at));else many.push_back(std::make_unique<QtCell>(contents[0],Look::alpha,false,at)); }
        QCoreApplication::processEvents();const auto created=t.nsecsElapsed()/1e6;const auto peak=objects();t.restart();
        for(auto& m:many)m->close();many.clear();QCoreApplication::processEvents();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);const auto destroyed=t.nsecsElapsed()/1e6;const auto after=objects();
        const auto prefix=QString::fromLatin1(rich?"richedit_":"qt_alpha_");
        scale.insert(prefix+QStringLiteral("create_show_ms"),created);scale.insert(prefix+QStringLiteral("destroy_ms"),destroyed);
        scale.insert(prefix+QStringLiteral("user_objects_added"),static_cast<int>(peak.first-before.first));scale.insert(prefix+QStringLiteral("gdi_objects_added"),static_cast<int>(peak.second-before.second));
        scale.insert(prefix+QStringLiteral("user_objects_residual"),static_cast<int>(after.first)-static_cast<int>(before.first));scale.insert(prefix+QStringLiteral("gdi_objects_residual"),static_cast<int>(after.second)-static_cast<int>(before.second));
    }
    std::printf("%s\n",QJsonDocument(scale).toJson(QJsonDocument::Compact).constData());
    DestroyWindow(source);CloseHandle(job);

    // Harness validity (not product acceptance). Factor outcomes are data.
    unsigned baseline{},baseline_ok{},oracle{},oracle_ok{},through{},through_ok{},stale{};
    for(const auto& r:results) {
        const auto u=r[QStringLiteral("uia")].toObject();const auto n=[&](const char* k) { return u[QLatin1String(k)].toInt(); };const auto b=[&](const char* k) { return u[QLatin1String(k)].toBool(); };
        stale+=b("stale_document_at_point_after_close");
        const auto provider=r[QStringLiteral("provider")].toString(),look=r[QStringLiteral("presentation")].toString();
        if(r[QStringLiteral("oracle_negative")].toBool()) { ++oracle;oracle_ok+=n("documents_exact")<n("documents_expected");continue; }
        if(provider==QLatin1String("system_richedit") && look==QLatin1String("opaque")) {
            ++baseline;baseline_ok+=n("error")==0 && n("documents_exact")==n("documents_expected") && b("words_ok") && b("lines_ok") && n("document_rects_cover_points")==n("points") && n("point_word_matches")==n("points") && n("hit_own")==n("points") && n("element_doc_matches")==n("points") && b("selection_ok") && b("retained_unavailable_after_close");
        }
        if(look==QLatin1String("click_through")) { ++through;through_ok+=n("hit_own")==0 && n("element_doc_matches")==0 && n("hit_source")==n("points"); }
    }
    const bool valid=loop==0 && !protocol_error && results.size()==specs.size() && baseline==3 && baseline_ok==3 && oracle==2 && oracle_ok==2 && through==9 && through_ok==9 && stale==0;
    std::printf("{\"event\":\"factor_summary\",\"harness_valid\":%s,\"cells\":%zu,\"expected_cells\":%zu,\"loop\":%d,\"native_baseline_ok\":%u,\"oracle_negative_detected\":%u,\"click_through_negative_ok\":%u,\"click_through_cells\":%u,\"stale_after_close\":%u,\"input_sent\":false,\"images_saved\":false,\"text_saved\":false}\n",
        valid?"true":"false",results.size(),specs.size(),loop,baseline_ok,oracle_ok,through_ok,through,stale);
    return valid?0:1;
}
