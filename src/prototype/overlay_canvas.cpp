#include "overlay_canvas.hpp"
#include <windows.h>
#include <QAccessibleWidget>
#include <QAccessibleObject>
#include <QApplication>
#include <QElapsedTimer>
#include <QPainter>
#include <QPointer>
#include <QWindow>
#include <limits>
#include <algorithm>

namespace okuread::prototype {
namespace {
struct LineDocument final:QObject {
    QPointer<Canvas> canvas;int begin{},end{},ordinal{},cursor{},selection_begin{},selection_end{};bool selected{};QAccessible::Id id{};
    LineDocument(Canvas* owner,int first,int last,int number):canvas(owner),begin(first),end(last),ordinal(number) { }
    ~LineDocument() override { if(id)QAccessible::deleteAccessibleInterface(id); }
};
class AccessibleLine final:public QAccessibleObject,public QAccessibleTextInterface {
public:
    explicit AccessibleLine(LineDocument* line):QAccessibleObject(line) { }
    LineDocument* line() const { return static_cast<LineDocument*>(object()); }
    bool isValid() const override { const auto* p=line();return p && p->canvas && p->canvas->accessibility_ready(); }
    QAccessibleInterface* parent() const override { return isValid()?QAccessible::queryAccessibleInterface(line()->canvas):nullptr; }
    QAccessibleInterface* child(int) const override { return nullptr; }
    int childCount() const override { return 0; }
    int indexOfChild(const QAccessibleInterface*) const override { return -1; }
    QWindow* window() const override { return isValid()?line()->canvas->windowHandle():nullptr; }
    QAccessible::Role role() const override { return QAccessible::Document; }
    QAccessible::State state() const override { QAccessible::State result;result.invalid=!isValid();result.readOnly=true;result.selectableText=true;result.invisible=!isValid() || !line()->canvas->isVisible();return result; }
    QRect rect() const override { QRect result;for(int i=0;i<characterCount();++i) { const auto box=characterRect(i);if(!box.isEmpty())result|=box; }return result; }
    void* interface_cast(QAccessible::InterfaceType type) override { return type==QAccessible::TextInterface?static_cast<QAccessibleTextInterface*>(this):QAccessibleObject::interface_cast(type); }
    QString text(QAccessible::Text type) const override {
        if(!isValid())return {};
        if(type==QAccessible::Name)return QStringLiteral("Recognized snapshot line %1").arg(line()->ordinal+1);
        return type==QAccessible::Value?text(0,-1):QString{};
    }
    int characterCount() const override { return isValid()?line()->end-line()->begin:0; }
    QString text(int begin,int end) const override { if(end==-1)end=characterCount();return isValid() && begin>=0 && end>=begin && end<=characterCount()?line()->canvas->spatial.text.mid(line()->begin+begin,end-begin):QString{}; }
    QRect characterRect(int offset) const override { return isValid() && offset>=0 && offset<characterCount()?line()->canvas->accessible_character(line()->begin+offset):QRect{}; }
    int offsetAtPoint(const QPoint& point) const override {
        // Discovery still respects word-plate holes. Once a Document has been
        // selected, RangeFromPoint must return its nearest text position.
        double distance=std::numeric_limits<double>::max();int found=-1;
        for(int i=0;i<characterCount();++i) { const auto box=characterRect(i);if(box.contains(point))return i;if(box.isEmpty())continue;const auto delta=point-box.center();const auto candidate=double(delta.x())*delta.x()+double(delta.y())*delta.y();if(candidate<distance) { distance=candidate;found=i; } }return found;
    }
    void selection(int index,int* begin,int* end) const override { *begin=*end=-1;if(isValid() && index==0 && line()->selected) { *begin=line()->selection_begin;*end=line()->selection_end; } }
    int selectionCount() const override { return isValid() && line()->selected?1:0; }
    void addSelection(int begin,int end) override { setSelection(0,begin,end); }
    void removeSelection(int index) override { if(isValid() && index==0 && line()->selected) { line()->selected=false;QAccessibleTextSelectionEvent event(line(),-1,-1);QAccessible::updateAccessibility(&event); } }
    void setSelection(int index,int begin,int end) override {
        if(!isValid() || index!=0)return;begin=std::clamp(begin,0,characterCount());end=std::clamp(end,0,characterCount());if(begin>end)std::swap(begin,end);
        auto* p=line();p->selected=begin<end;p->selection_begin=begin;p->selection_end=end;p->cursor=end;QAccessibleTextSelectionEvent event(p,begin,end);QAccessible::updateAccessibility(&event);
    }
    int cursorPosition() const override { return isValid()?line()->cursor:0; }
    void setCursorPosition(int position) override { if(!isValid())return;auto* p=line();p->cursor=std::clamp(position,0,characterCount());p->selected=false;QAccessibleTextCursorEvent event(p,p->cursor);QAccessible::updateAccessibility(&event); }
    void scrollToSubstring(int,int) override { }
    QString attributes(int offset,int* begin,int* end) const override { if(offset<0 || offset>=characterCount()) { *begin=*end=-1;return {}; }*begin=0;*end=characterCount();return QStringLiteral("read-only:true;"); }
};
class AccessibleCanvas final:public QAccessibleWidget {
public:
    explicit AccessibleCanvas(Canvas* canvas):QAccessibleWidget(canvas,QAccessible::Window) { }
    Canvas* canvas() const { return static_cast<Canvas*>(widget()); }
    bool isValid() const override { return canvas() && canvas()->accessibility_ready(); }
    int childCount() const override { return isValid()?canvas()->accessible_document_count():0; }
    QAccessibleInterface* child(int index) const override { return isValid()?canvas()->accessible_document(index):nullptr; }
    int indexOfChild(const QAccessibleInterface* item) const override { for(int i=0;i<childCount();++i)if(child(i)==item)return i;return -1; }
    QAccessibleInterface* childAt(int x,int y) const override { return isValid()?canvas()->accessible_document_at(QPoint(x,y)):nullptr; }
    QAccessible::State state() const override { auto result=QAccessibleWidget::state();result.invalid=!isValid();result.focusable=false;return result; }
    QStringList actionNames() const override { return {}; }
    void doAction(const QString&) override { }
};
}
struct Canvas::Accessibility { bool live{true};QAccessible::Id root{};std::vector<std::unique_ptr<LineDocument>> lines; };
void SpatialText::build(const SnapshotPage& page,const RenderPlan& plan) {
    text.clear();characters.clear();words.clear();std::optional<unsigned> line;
    if(!plan.complete)return;
    for(size_t i=0;i<page.words.size() && i<plan.glyphs.size();++i) {
        const auto& word=page.words[i];const auto& glyph=plan.glyphs[i];if(!glyph.drawable || glyph.character_ink.size()!=word.text.size())continue;
        QVector<QRectF> boxes;bool valid=true;
        for(const auto& ink:glyph.character_ink) { const auto box=glyph.to_source.mapRect(ink);if(ink.isEmpty() || box.isEmpty() || !(plan.clip&QRegion(box.toAlignedRect())).rectCount()) { valid=false;break; }boxes.push_back(box); }
        if(!valid)continue;
        if(line) {
            // UIA word/line ranges include their trailing separator. Anchor
            // that zero-width caret at the preceding run, never at (0,0).
            // Otherwise the Qt provider unions the word with desktop origin.
            const auto previous=characters.back();const auto& prior=words.back();const bool rtl=text.mid(prior.begin,prior.end-prior.begin).isRightToLeft();
            text+=*line==word.line?QChar(' '):QChar('\n');characters.push_back(QRectF(rtl?previous.left():previous.right(),previous.top(),0,previous.height()));
        }
        const auto begin=static_cast<int>(text.size());text+=word.text;characters+=boxes;words.push_back({begin,static_cast<int>(text.size()),glyph.plate});line=word.line;
    }
}
int SpatialText::offset(QPointF point) const {
    for(const auto& word:words)if(word.plate.containsPoint(point,Qt::OddEvenFill)) {
        double closest=std::numeric_limits<double>::max();int found=-1;
        for(int i=word.begin;i<word.end;++i) { const auto box=characters[i];if(box.contains(point))return i;const auto delta=point-box.center();const auto distance=delta.x()*delta.x()+delta.y()*delta.y();if(distance<closest) { closest=distance;found=i; } }return found;
    }return -1;
}
Canvas::Canvas(Surface surface):QWidget(nullptr,Qt::Tool|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|Qt::WindowTransparentForInput|Qt::WindowDoesNotAcceptFocus),surface_(surface) {
    accessibility_=std::make_unique<Accessibility>();
    if(surface==Surface::alpha)setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);setAttribute(Qt::WA_TransparentForMouseEvents);setFocusPolicy(Qt::NoFocus);
    setAccessibleName(QStringLiteral("Recognized words on the desktop"));setAccessibleIdentifier(QStringLiteral("overlayText"));
    if(auto* existing=QAccessible::queryAccessibleInterface(this))QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(existing));
    accessibility_->root=QAccessible::registerAccessibleInterface(new AccessibleCanvas(this));
}
Canvas::~Canvas() { accessibility_->live=false;accessibility_->lines.clear();if(accessibility_->root)QAccessible::deleteAccessibleInterface(accessibility_->root); }
bool Canvas::prepare() {
    plan=build_render_plan(page,QApplication::palette());return prepare_accessibility();
}
bool Canvas::prepare(SnapshotPage prepared_page,RenderPlan prepared_plan) {
    page=std::move(prepared_page);plan=std::move(prepared_plan);return prepare_accessibility();
}
bool Canvas::prepare_accessibility() {
    QElapsedTimer timer;timer.start();accessibility_->live=false;accessibility_->lines.clear();spatial.build(page,plan);
    presentation_={};presentation_.planned_words=static_cast<unsigned>(std::count_if(plan.glyphs.begin(),plan.glyphs.end(),[](const Glyph& glyph) { return glyph.drawable; }));
    presentation_.spatial_words=static_cast<unsigned>(spatial.words.size());
    // Each painted line is a real child Document with its own text range.
    // This preserves Qt's boundary semantics and avoids its verified Windows
    // multi-line range walk defect. No extra widgets or HWNDs are created.
    for(int begin=0;begin<spatial.text.size();) {
        auto end=spatial.text.indexOf(QChar('\n'),begin);if(end<0)end=spatial.text.size();
        auto line=std::make_unique<LineDocument>(this,begin,end,static_cast<int>(accessibility_->lines.size()));line->id=QAccessible::registerAccessibleInterface(new AccessibleLine(line.get()));accessibility_->lines.push_back(std::move(line));begin=end+1;
    }
    accessibility_->live=true;accessibility_ms=timer.nsecsElapsed()/1e6;recolor();return plan.complete;
}
bool Canvas::accessibility_ready() const { return accessibility_ && accessibility_->live; }
int Canvas::accessible_document_count() const { return accessibility_ready()?static_cast<int>(accessibility_->lines.size()):0; }
QAccessibleInterface* Canvas::accessible_document(int index) const { return index>=0 && index<accessible_document_count()?QAccessible::accessibleInterface(accessibility_->lines[index]->id):nullptr; }
QAccessibleInterface* Canvas::accessible_document_at(const QPoint& point) const { const auto offset=accessible_offset(point);for(int i=0;i<accessible_document_count();++i) { const auto& line=*accessibility_->lines[i];if(offset>=line.begin && offset<line.end)return accessible_document(i); }return nullptr; }
void Canvas::publish_accessibility() {
    if(!accessibility_ready())return;const QPointer<Canvas> live(this);QAccessibleEvent changed(this,QAccessible::ObjectReorder);QAccessible::updateAccessibility(&changed);if(!live)return;
    for(int i=0;i<accessible_document_count();++i) { auto* line=accessibility_->lines[i].get();QAccessibleTextInsertEvent inserted(line,0,spatial.text.mid(line->begin,line->end-line->begin));QAccessible::updateAccessibility(&inserted);if(!live)return; }
}
void Canvas::recolor() {
    HIGHCONTRASTW contrast{sizeof(contrast)};const bool high=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) && (contrast.dwFlags&HCF_HIGHCONTRASTON);
    auto palette=QApplication::palette();const auto color=[](int role) { const auto rgb=GetSysColor(role);return QColor(GetRValue(rgb),GetGValue(rgb),GetBValue(rgb)); };
    if(high) { palette.setColor(QPalette::WindowText,color(COLOR_WINDOWTEXT));palette.setColor(QPalette::Window,color(COLOR_WINDOW)); }plan.apply_palette(palette,high);update();
}
bool Canvas::set_reading_target(bool enabled) {
    native_failure_stage=11;
    const bool visible=isVisible();const auto old=reinterpret_cast<HWND>(winId());DWORD affinity=WDA_EXCLUDEFROMCAPTURE;
    if(native_policy_initialized_ && !GetWindowDisplayAffinity(old,&affinity))return false;
    setAttribute(Qt::WA_TransparentForMouseEvents,!enabled);
    setWindowFlag(Qt::WindowTransparentForInput,!enabled);reading_target=enabled;
    const auto window=reinterpret_cast<HWND>(winId());
    auto style=GetWindowLongPtrW(window,GWL_EXSTYLE);style|=WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW;
    if(enabled)style&=~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);else style|=WS_EX_TRANSPARENT;
    native_failure_stage=12;SetLastError(0);const auto previous=SetWindowLongPtrW(window,GWL_EXSTYLE,style);const auto error=GetLastError();
    // Synchronous style callbacks may leave a last-error value even when the
    // API succeeds. Only a zero return plus nonzero last error means failure.
    if(previous==0 && error!=ERROR_SUCCESS)return false;
    // Region-shaped opaque plates use ordinary backing-store painting. Qt's
    // per-pixel-alpha flush independently calls UpdateLayeredWindowIndirect
    // with rounded logical frameGeometry, overriding exact native placement.
    // Global alpha stays fully opaque; only the explicit window region has holes.
    if(surface_==Surface::shaped_plates && !SetLayeredWindowAttributes(window,0,255,LWA_ALPHA))return false;
    // Qt can recreate or hide a top-level HWND after a flag change. Restore
    // its explicit capture policy and identity before making it visible again.
    native_failure_stage=13;if(!SetWindowDisplayAffinity(window,affinity))return false;
    native_failure_stage=14;if(!SetPropW(window,L"OkuReadPrototype.SpatialOverlay",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()))) || !apply_region())return false;
    if(visible)show();
    native_failure_stage=15;if(page.desktop.width>0 && page.desktop.height>0 && !SetWindowPos(window,HWND_TOPMOST,page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height,SWP_NOACTIVATE))return false;
    native_failure_stage=16;
    DWORD applied{},layer_flags{};BYTE opacity{};
    const bool plate_policy=surface_!=Surface::shaped_plates || (GetLayeredWindowAttributes(window,nullptr,&opacity,&layer_flags) && opacity==255 && layer_flags==LWA_ALPHA);
    const bool okay=plate_policy && GetWindowDisplayAffinity(window,&applied) && applied==affinity && ((GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TRANSPARENT)!=0)==!enabled;
    native_policy_initialized_=okay;if(okay)native_failure_stage=0;return okay;
}
bool Canvas::exclude_own_windows(const QVector<QRect>& rectangles) {
    QRegion blocked;for(const auto& rectangle:rectangles)blocked|=QRegion(rectangle.translated(-page.desktop.x,-page.desktop.y));
    blocked&=QRegion(0,0,page.desktop.width,page.desktop.height);
    if(blocked==blocked_)return true;blocked_=std::move(blocked);update();
    return apply_region();
}
bool Canvas::apply_region() {
    // The HWND always wraps actual plates. Global click-through remains a
    // separate policy; alpha-zero margins never intercept the source app.
    QRegion words;for(const auto& word:spatial.words)words|=QRegion(word.plate.toPolygon());
    QRegion visible=plan.clip&words;
    visible-=blocked_;
    // Diagnostic candidates only, not a claim of compositor scanout. This
    // uses cached word boxes on region changes, never text shaping or pixels.
    presentation_.visible_plate_candidates=static_cast<unsigned>(std::count_if(spatial.words.begin(),spatial.words.end(),[&](const SpatialWord& word) { return visible.intersects(word.plate.boundingRect().toAlignedRect()); }));
    const auto region=CreateRectRgn(0,0,0,0);if(!region)return false;
    for(const auto& rectangle:visible) {
        const auto piece=CreateRectRgn(rectangle.x(),rectangle.y(),rectangle.x()+rectangle.width(),rectangle.y()+rectangle.height());
        if(!piece) { DeleteObject(region);return false; }
        const auto combined=CombineRgn(region,region,piece,RGN_OR);DeleteObject(piece);if(combined==ERROR) { DeleteObject(region);return false; }
    }
    if(!SetWindowRgn(reinterpret_cast<HWND>(winId()),region,TRUE)) { DeleteObject(region);return false; }return true;
}
bool Canvas::position_native() {
    if(!set_reading_target(reading_target))return false;
    // Changing a Qt window flag can replace its HWND. Never retain a handle
    // across that operation, even when the QWidget itself stays alive.
    const auto window=reinterpret_cast<HWND>(winId());
    native_failure_stage=21;if(!SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE))return false;DWORD affinity{};excluded=GetWindowDisplayAffinity(window,&affinity) && affinity==WDA_EXCLUDEFROMCAPTURE;
    if(!excluded || !SetPropW(window,L"OkuReadPrototype.SpatialOverlay",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()))))return false;
    native_failure_stage=22;const bool okay=SetWindowPos(window,HWND_TOPMOST,page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height,SWP_NOACTIVATE)!=FALSE;if(okay)native_failure_stage=0;return okay;
}
QRect Canvas::accessible_character(int offset) const {
    if(offset<0 || offset>=spatial.characters.size() || spatial.characters[offset].isNull())return {};
    const auto ratio=windowHandle()?windowHandle()->devicePixelRatio():1.0;const auto origin=mapToGlobal(QPoint(0,0));const auto box=spatial.characters[offset];
    if(blocked_.intersects(box.toAlignedRect()))return {};
    return QRectF(QPointF(origin)+box.topLeft()/ratio,box.size()/ratio).toAlignedRect();
}
int Canvas::accessible_offset(const QPoint& point) const {
    const auto ratio=windowHandle()?windowHandle()->devicePixelRatio():1.0;const auto native=QPointF(point-mapToGlobal(QPoint(0,0)))*ratio;
    return plan.clip.contains(native.toPoint()) && !blocked_.contains(native.toPoint())?spatial.offset(native):-1;
}
bool Canvas::nativeEvent(const QByteArray&,void* native_message,qintptr* result) {
    const auto* message=static_cast<MSG*>(native_message);if(message->message==WM_NCHITTEST) { *result=reading_target?HTCLIENT:HTTRANSPARENT;return true; }
    if(message->message==WM_WINDOWPOSCHANGING && native_policy_initialized_ && page.desktop.valid()) {
        // QWidget's integer logical geometry cannot represent every physical
        // pixel at fractional DPI. Hold the capture-space rectangle through
        // its later show/style geometry updates using documented WINDOWPOS.
        auto* position=reinterpret_cast<WINDOWPOS*>(message->lParam);
        if(!(position->flags&SWP_NOMOVE)) { position->x=page.desktop.x;position->y=page.desktop.y; }
        if(!(position->flags&SWP_NOSIZE)) { position->cx=page.desktop.width;position->cy=page.desktop.height; }
        *result=0;return true;
    }
    if(message->message==WM_MOUSEACTIVATE) { *result=MA_NOACTIVATE;return true; }return false;
}
void Canvas::paintEvent(QPaintEvent*) { ++presentation_.paint_events;QPainter painter(this);painter.setRenderHint(QPainter::TextAntialiasing);const auto ratio=windowHandle()?windowHandle()->devicePixelRatio():1.0;painter.scale(1/ratio,1/ratio);painter.setClipRegion(plan.clip-blocked_);plan.paint(painter); }
}
