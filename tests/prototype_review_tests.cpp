#include "shell.hpp"
#include "isolated_desktop.hpp"
#include "overlay_canvas.hpp"
#include "reading_view.hpp"
#include "../tools/prototype/generated_reading_data.hpp"
#include <windows.h>
#include <richedit.h>
#include <commctrl.h>
#include <QAccessible>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QWindow>
#include <iostream>
#include <stdexcept>
#include <tuple>

namespace {
void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
bool until(const std::function<bool()>& ready,int timeout=5000) {
    QElapsedTimer elapsed;elapsed.start();
    while(!ready() && elapsed.elapsed()<timeout) { QEventLoop loop;QTimer::singleShot(10,&loop,&QEventLoop::quit);loop.exec(); }
    return ready();
}
QSet<quintptr> own_tagged_windows() {
    QSet<quintptr> result;EnumWindows([](HWND window,LPARAM context)->BOOL {
        DWORD pid{};GetWindowThreadProcessId(window,&pid);
        if(pid==GetCurrentProcessId() && (GetPropW(window,L"OkuReadPrototype.Kind") || GetPropW(window,L"OkuReadPrototype.Reading") || GetPropW(window,L"OkuReadPrototype.SpatialOverlay")))reinterpret_cast<QSet<quintptr>*>(context)->insert(reinterpret_cast<quintptr>(window));return TRUE;
    },reinterpret_cast<LPARAM>(&result));return result;
}
QString native_text(HWND child) {
    std::wstring value(static_cast<size_t>(GetWindowTextLengthW(child))+1,L'\0');const auto copied=GetWindowTextW(child,value.data(),static_cast<int>(value.size()));value.resize(copied);
    return QString::fromStdWString(value).replace(QStringLiteral("\r\n"),QStringLiteral("\n")).replace(QChar('\r'),QChar('\n'));
}
struct StreamReentry { std::function<void()> action;bool entered{},threw{},inside_callback{},after_stream{}; };
struct ReentrantTransfer { EDITSTREAM original;StreamReentry& fixture; };
DWORD CALLBACK callback_reentry(DWORD_PTR cookie,LPBYTE buffer,LONG requested,LONG* read) noexcept {
    auto& transfer=*reinterpret_cast<ReentrantTransfer*>(cookie);auto& fixture=transfer.fixture;
    if(!fixture.entered) { fixture.entered=true;try { fixture.action(); }catch(...) { fixture.threw=true; } }
    return transfer.original.pfnCallback(transfer.original.dwCookie,buffer,requested,read);
}
LRESULT CALLBACK stream_reentry(HWND child,UINT message,WPARAM wparam,LPARAM lparam,UINT_PTR,DWORD_PTR context) noexcept {
    auto& fixture=*reinterpret_cast<StreamReentry*>(context);
    if(message==EM_STREAMIN && !fixture.entered && fixture.after_stream) {
        const auto result=DefSubclassProc(child,message,wparam,lparam);fixture.entered=true;try { fixture.action(); }catch(...) { fixture.threw=true; }return result;
    }
    if(message==EM_STREAMIN && !fixture.entered && fixture.inside_callback) {
        auto& stream=*reinterpret_cast<EDITSTREAM*>(lparam);ReentrantTransfer transfer{stream,fixture};stream.dwCookie=reinterpret_cast<DWORD_PTR>(&transfer);stream.pfnCallback=callback_reentry;
        const auto result=DefSubclassProc(child,message,wparam,lparam);stream.dwCookie=transfer.original.dwCookie;stream.pfnCallback=transfer.original.pfnCallback;return result;
    }
    if(message==EM_STREAMIN && !fixture.entered) { fixture.entered=true;try { fixture.action(); }catch(...) { fixture.threw=true; } }
    return DefSubclassProc(child,message,wparam,lparam);
}
LRESULT CALLBACK stale_style_error(HWND window,UINT message,WPARAM wparam,LPARAM lparam,UINT_PTR,DWORD_PTR context) noexcept {
    const auto result=DefSubclassProc(window,message,wparam,lparam);
    if(message==WM_STYLECHANGED && static_cast<int>(wparam)==GWL_EXSTYLE) { *reinterpret_cast<bool*>(context)=true;SetLastError(ERROR_ACCESS_DENIED); }
    return result;
}
LRESULT CALLBACK discard_stream(HWND window,UINT message,WPARAM wparam,LPARAM lparam,UINT_PTR,DWORD_PTR) noexcept {
    const auto result=DefSubclassProc(window,message,wparam,lparam);
    // The producer callback completed successfully, but the public control
    // lost the text before the caller could commit. This must fail readback.
    if(message==EM_STREAMIN)SetWindowTextW(window,L"");
    return result;
}
std::vector<QAccessibleInterface*> documents(QAccessibleInterface* root) {
    std::vector<QAccessibleInterface*> result;
    const auto visit=[&](auto&& self,QAccessibleInterface* item,int depth)->void {
        if(!item || depth>4)return;
        if(item->role()==QAccessible::Document && item->textInterface()) { result.push_back(item);return; }
        for(int i=0;i<item->childCount();++i)self(self,item->child(i),depth+1);
    };visit(visit,root,0);return result;
}
void generated_canvas(okuread::prototype::Canvas& canvas) {
    using namespace okuread::prototype;
    canvas.page.desktop={-1600,-200,800,480};canvas.setGeometry(-1600,-200,800,480);
    const QStringList words={QStringLiteral("Alpha"),QStringLiteral("One"),QStringLiteral("Beta"),QStringLiteral("Two"),QStringLiteral("Gamma"),QStringLiteral("Three")};
    for(unsigned i=0;i<6;++i) { SnapshotWord word;word.text=words[i];const float x=10.F+170.F*(i%2),y=10.F+80.F*(i/2);word.quad={x,y,x+140,y,x+140,y+40,x,y+40};word.confidence=.99F;word.ink_fitted=true;word.line=i/2;canvas.page.words.push_back(std::move(word)); }
    require(canvas.prepare(),"Generated review fixture exceeded its visual layout budget.");
    require(canvas.spatial.text==QStringLiteral("Alpha One\nBeta Two\nGamma Three"),"The independent generated line oracle is invalid.");
}
struct NativePrint { int width{},height{};RECT format{};std::vector<DWORD> pixels; };
NativePrint print_native(HWND child) {
    RECT bounds{};require(GetClientRect(child,&bounds)!=FALSE,"Cannot measure our generated RichEdit.");
    const int width=bounds.right,height=bounds.bottom;require(width>32 && height>32,"Reading child remained at its creation size.");
    NativePrint result{width,height,{},{}};SendMessageW(child,EM_GETRECT,0,reinterpret_cast<LPARAM>(&result.format));
    BITMAPINFO information{};information.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);information.bmiHeader.biWidth=width;information.bmiHeader.biHeight=-height;information.bmiHeader.biPlanes=1;information.bmiHeader.biBitCount=32;information.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto dc=CreateCompatibleDC(nullptr);require(dc!=nullptr,"Generated memory DC unavailable.");
    const auto bitmap=CreateDIBSection(dc,&information,DIB_RGB_COLORS,&pixels,nullptr,0);if(!bitmap) { DeleteDC(dc);throw std::runtime_error("Generated memory DIB unavailable."); }
    const auto previous=SelectObject(dc,bitmap);FillRect(dc,&bounds,GetSysColorBrush(COLOR_WINDOW));
    SendMessageW(child,WM_PRINT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT|PRF_ERASEBKGND|PRF_CHILDREN);GdiFlush();
    result.pixels.assign(static_cast<DWORD*>(pixels),static_cast<DWORD*>(pixels)+static_cast<size_t>(width)*height);
    SelectObject(dc,previous);DeleteObject(bitmap);DeleteDC(dc);
    return result;
}
unsigned changed_text_pixels(const NativePrint& blank,const NativePrint& painted) {
    unsigned changed{};
    const auto left=std::max<LONG>(0,std::max(blank.format.left,painted.format.left)),right=std::min<LONG>(std::min(blank.width,painted.width),std::min(blank.format.right,painted.format.right));
    const auto top=std::max<LONG>(0,std::max(blank.format.top,painted.format.top)),bottom=std::min<LONG>(std::min(blank.height,painted.height),std::min(blank.format.bottom,painted.format.bottom));
    require(right>left && bottom>top,"Generated print formatting rectangle is empty.");
    for(auto y=top;y<bottom;++y)for(auto x=left;x<right;++x) { changed+=(blank.pixels[static_cast<size_t>(y)*blank.width+x]&0xffffffU)!=(painted.pixels[static_cast<size_t>(y)*painted.width+x]&0xffffffU); }return changed;
}
void native_paint() {
    using namespace okuread::prototype;unsigned pages{},ink{};
    for(const unsigned kind:{0U,1U,2U}) {
        ReadingView view({});require(view.set_font(kind==2?72:kind==1?36:12,QStringLiteral("Segoe UI")),"Generated painting font unavailable.");const auto root=reinterpret_cast<HWND>(view.handle()),child=GetDlgItem(root,1001);
        if(kind)require(SetWindowPos(root,nullptr,0,0,560,440,SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER)!=FALSE,"Generated painting viewport unavailable.");
        const auto blank=print_native(child);require(changed_text_pixels(blank,print_native(child))==0,"Empty-control negative print oracle is unstable.");
        const auto sample=kind?QString::fromStdWString(okuread::prototype::test::generated_reading_data(kind,2)):QStringLiteral("Generated reading paint check.\nSecond line: Şehir 12345.\nThird unchanged line.");
        require(view.set_document(sample) && !IsWindowVisible(root) && view.contract(),"Hidden generated reading document is not ready.");
        const auto changed=changed_text_pixels(blank,print_native(child));std::cout<<"{\"event\":\"native_paint_case\",\"case\":"<<kind<<",\"changed_pixels\":"<<changed<<",\"first_visible_line\":"<<SendMessageW(child,EM_GETFIRSTVISIBLELINE,0,0)<<"}\n";require(changed>20,"Generated reading document is no different from an empty text client.");ink+=changed;++pages;
        require(!IsWindowVisible(root),"Generated painting exposed its native root.");
    }
    std::cout<<"{\"event\":\"native_reading_memory_paint\",\"passed\":true,\"pages_checked\":"<<pages<<",\"changed_text_pixels\":"<<ink<<",\"empty_negative_control\":true,\"desktop_used\":false,\"images_saved\":false}\n";
}
}
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    const QString scenario=argc>1?QString::fromLocal8Bit(argv[1]):QString{};
    qputenv("QT_QPA_PLATFORM",scenario==QStringLiteral("paint") || scenario==QStringLiteral("visual") || scenario==QStringLiteral("diagnostics") || scenario==QStringLiteral("lifecycle") || scenario.startsWith(QStringLiteral("native-"))?"windows":"offscreen");
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    try {
        using namespace okuread::prototype;
        if(scenario==QStringLiteral("quit-child")) {
            Shell shell(true);shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Quit child did not obtain its generated snapshot.");
            std::cout<<"{\"worker_pid\":"<<shell.qualification_worker_pid()<<"}\n"<<std::flush;char instruction{};DWORD received{};
            require(ReadFile(GetStdHandle(STD_INPUT_HANDLE),&instruction,1,&received,nullptr) && received==1 && instruction=='Q',"Quit child instruction missing.");
            FixtureFaults faults;faults.before_clear=[] { Sleep(10000); };shell.fixture_faults(std::move(faults));shell.quit();return 99;
        } else if(scenario==QStringLiteral("quit-deadline")) {
            const auto job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            require(job && SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)),"Quit fixture job unavailable.");
            QProcess child;child.setProgram(QCoreApplication::applicationFilePath());child.setArguments({QStringLiteral("quit-child")});child.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });child.start();
            require(child.waitForStarted(2000),"Quit fixture did not start.");const auto process=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(child.processId()));const bool assigned=process && AssignProcessToJobObject(job,process);if(process)CloseHandle(process);require(assigned,"Quit fixture lifetime was not secured.");
            QByteArray receipt;require(until([&] { receipt+=child.readAllStandardOutput();return receipt.contains('\n'); }),"Quit fixture worker receipt missing.");
            const auto data=QJsonDocument::fromJson(receipt).object();const auto worker=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,static_cast<DWORD>(data.value("worker_pid").toInt()));require(worker!=nullptr,"Quit fixture worker identity could not be pinned.");
            QElapsedTimer timer;timer.start();child.write("Q",1);child.waitForBytesWritten(1000);const bool ended=child.waitForFinished(8000);const auto elapsed=timer.elapsed();const bool worker_ended=WaitForSingleObject(worker,500)==WAIT_OBJECT_0;CloseHandle(worker);CloseHandle(job);
            require(ended && child.exitCode()==124 && elapsed>=4500 && elapsed<8000 && worker_ended,"Explicit Quit's independent deadline did not remove its blocked process and worker.");
            std::cout<<"{\"event\":\"blocked_quit_deadline\",\"passed\":true,\"exit_code\":124,\"elapsed_ms\":"<<elapsed<<",\"worker_exited\":true}\n";
        } else if(scenario==QStringLiteral("request-budget")) {
            Shell shell(true);shell.fixture_worker_stalls(true,true);FixtureFaults faults;faults.request_deadline_ms=650;shell.fixture_faults(std::move(faults));
            QElapsedTimer elapsed;elapsed.start();shell.refresh();
            require(until([&] { return !shell.worker_running() && !shell.qualification_session_open(); },3000),"Progress packets extended a stalled request beyond its absolute deadline.");
            require(elapsed.elapsed()>=500 && shell.diagnostics().progress_messages>=25 && !shell.has_snapshot() && shell.document().isEmpty(),"The absolute request deadline did not exercise sustained progress and clear authority.");
            std::cout<<"{\"event\":\"chatty_stall_request_deadline\",\"passed\":true,\"elapsed_ms\":"<<elapsed.elapsed()<<",\"progress_packets\":"<<shell.diagnostics().progress_messages<<"}\n";
        } else if(scenario==QStringLiteral("native-style-error")) {
            Canvas canvas;generated_canvas(canvas);require(canvas.position_native(),"Style result fixture could not initialize.");bool injected{};const auto window=reinterpret_cast<HWND>(canvas.winId());
            require(SetWindowSubclass(window,stale_style_error,64,reinterpret_cast<DWORD_PTR>(&injected))!=FALSE,"Style result fixture could not subclass its own HWND.");
            const bool applied=canvas.set_reading_target(false);RemoveWindowSubclass(window,stale_style_error,64);
            require(injected && applied,"A successful style call was misclassified by last error left in a synchronous window callback.");
            require(!IsWindowVisible(window),"The native style fixture became visible.");
            std::cout<<"{\"event\":\"native_style_callback_last_error\",\"passed\":true,\"injected_error\":5,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-overlay-holes")) {
            Canvas canvas;generated_canvas(canvas);require(canvas.position_native(),"Hidden overlay could not establish its native recipe.");QCoreApplication::processEvents();
            const auto first=canvas.spatial.words.front().plate.boundingRect().toAlignedRect(),second=canvas.spatial.words[1].plate.boundingRect().toAlignedRect();
            const auto first_point=canvas.accessible_character(0).center(),second_point=canvas.accessible_character(canvas.spatial.words[1].begin).center();
            for(const bool reading:{false,true,false,true}) {
                require(canvas.set_reading_target(reading),"Qt/native input flags failed to toggle.");QCoreApplication::processEvents();
                require(canvas.windowFlags().testFlag(Qt::WindowTransparentForInput)==!reading,"Qt input flag diverges from the reading switch.");
                require(canvas.exclude_own_windows({first.translated(canvas.page.desktop.x,canvas.page.desktop.y)}),"Own-window exclusion failed.");
                require(canvas.accessible_offset(first_point)==-1 && !canvas.accessible_document_at(first_point) && canvas.accessible_character(0).isEmpty(),"Occluded overlay text is still discoverable.");
                std::cout<<"{\"event\":\"overlay_hole_point\",\"reading\":"<<(reading?"true":"false")<<",\"offset\":"<<canvas.accessible_offset(second_point)<<",\"first_x\":"<<first_point.x()<<",\"second_x\":"<<second_point.x()<<",\"current_second_x\":"<<canvas.accessible_character(canvas.spatial.words[1].begin).center().x()<<"}\n";
                require(canvas.accessible_offset(second_point)>=0,"Own-window exclusion hid unrelated text.");
                const auto region=CreateRectRgn(0,0,0,0);require(region && GetWindowRgn(reinterpret_cast<HWND>(canvas.winId()),region)!=ERROR,"Native overlay region unavailable.");
                require(!PtInRegion(region,first.center().x(),first.center().y()) && PtInRegion(region,second.center().x(),second.center().y()),"The HWND input region covers an own-window hole or loses another plate.");DeleteObject(region);
                QImage painted(canvas.page.desktop.width,canvas.page.desktop.height,QImage::Format_ARGB32_Premultiplied);painted.setDevicePixelRatio(canvas.devicePixelRatioF());painted.fill(Qt::transparent);canvas.render(&painted);
                unsigned alpha{};for(int y=first.top();y<=first.bottom();++y)for(int x=first.left();x<=first.right();++x)if(painted.rect().contains(x,y))alpha+=qAlpha(painted.pixel(x,y))>0;
                require(alpha==0,"The overlay painted over an excluded own-window rectangle.");
                require(canvas.exclude_own_windows({}) && canvas.accessible_offset(first_point)>=0,"Moving an own window did not restore the uncovered plate.");
                require(!IsWindowVisible(reinterpret_cast<HWND>(canvas.winId())),"The hidden clipping fixture became visible.");
            }
            std::cout<<"{\"event\":\"native_overlay_window_holes\",\"passed\":true,\"toggles\":4,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-overlay-stages")) {
            Canvas canvas;generated_canvas(canvas);require(canvas.position_native(),"Generated presentation fixture could not initialize.");
            auto state=canvas.presentation();require(state.planned_words==6 && state.spatial_words==6 && state.visible_plate_candidates==6 && state.paint_events==0,"Presentation stages do not describe the generated words.");
            const auto first=canvas.spatial.words.front().plate.boundingRect().toAlignedRect().translated(canvas.page.desktop.x,canvas.page.desktop.y);
            require(canvas.exclude_own_windows({first}) && canvas.presentation().visible_plate_candidates==5,"Own-window clipping was not distinguished from planned words.");
            require(canvas.exclude_own_windows({QRect(canvas.page.desktop.x,canvas.page.desktop.y,canvas.page.desktop.width,canvas.page.desktop.height)}),"Generated full-window hole failed.");
            state=canvas.presentation();require(state.planned_words==6 && state.spatial_words==6 && state.visible_plate_candidates==0,"Fully hidden plates still counted as visible candidates.");
            RECT region{};require(GetWindowRgnBox(reinterpret_cast<HWND>(canvas.winId()),&region)==NULLREGION,"The fully clipped HWND retained an input/paint region.");
            require(canvas.exclude_own_windows({}) && canvas.presentation().visible_plate_candidates==6,"Uncovering a cluster did not restore its cached presentation candidates.");
            QImage image(canvas.page.desktop.width,canvas.page.desktop.height,QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);canvas.render(&image);
            require(canvas.presentation().paint_events>0,"The own-window paint-event diagnostic did not observe rendering.");
            Canvas protected_canvas;generated_canvas(protected_canvas);auto protected_word=protected_canvas.page.words.front();
            protected_word.verification=true;protected_word.geometry_valid=false;protected_word.quad={0,0,800,0,800,480,0,480};protected_canvas.page.words.push_back(std::move(protected_word));
            require(protected_canvas.prepare() && protected_canvas.position_native(),"Protected-source stage fixture failed.");
            state=protected_canvas.presentation();require(state.planned_words==6 && state.spatial_words==0 && state.visible_plate_candidates==0,"A planned-glyph count falsely established drawable text after source protection.");
            require(!IsWindowVisible(reinterpret_cast<HWND>(canvas.winId())) && !IsWindowVisible(reinterpret_cast<HWND>(protected_canvas.winId())),"Presentation-stage fixtures became visible.");
            std::cout<<"{\"event\":\"native_overlay_presentation_stages\",\"passed\":true,\"own_window_clipping\":true,\"source_protection_can_hide_planned_glyphs\":true,\"scanout_claimed\":false,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-continuity")) {
            ReadingView view({});require(view.set_font(48,QStringLiteral("Segoe UI")),"Continuous reading font unavailable.");
            const auto content=QString::fromStdWString(okuread::prototype::test::generated_reading_data(0,100));
            require(view.set_document(content),"Continuous reading fixture failed to publish.");
            const auto child=GetDlgItem(reinterpret_cast<HWND>(view.handle()),1001);
            require(native_text(child)==content,"The public reading document exposes only a viewport slice of the accepted snapshot.");
        } else if(scenario==QStringLiteral("native-publication")) {
            auto owned=std::make_unique<ReadingView>(ReadingView::Actions{});auto& view=*owned;const auto root=reinterpret_cast<HWND>(view.handle()),child=GetDlgItem(root,1001);unsigned maximum{};
            require(view.set_document(QStringLiteral("Previously committed generated page")),"Publication fixture did not initialize.");
            StreamReentry fixture;fixture.after_stream=true;fixture.action=[&] { maximum=std::max(maximum,static_cast<unsigned>(native_text(child).size()));fixture.entered=false; };
            require(SetWindowSubclass(child,stream_reentry,47,reinterpret_cast<DWORD_PTR>(&fixture))!=FALSE,"Publication stream observer unavailable.");
            const auto content=QString::fromStdWString(okuread::prototype::test::generated_reading_data(0,100));const bool committed=view.set_document(content);RemoveWindowSubclass(child,stream_reentry,47);
            const auto visible=static_cast<unsigned>(native_text(child).size());std::cout<<"{\"event\":\"native_publication_boundary\",\"largest_exposed_characters\":"<<maximum<<",\"committed_document_characters\":"<<visible<<",\"desktop_used\":false}\n";
            require(committed && !fixture.threw && maximum==visible && native_text(child)==content,"The native publication omitted accepted snapshot text.");
            require(!GetPropW(root,L"OkuReadPrototype.LayoutHost"),"Continuous reading retained an unnecessary layout HWND.");
            owned.reset();require(!IsWindow(root) && !IsWindow(child),"Reading windows survived document destruction.");
        } else if(scenario==QStringLiteral("native-reentrant")) {
            for(const bool clearing:{false,true})for(const bool inside:{false,true}) {
                ReadingView view({});const auto root=reinterpret_cast<HWND>(view.handle()),child=GetDlgItem(root,1001);
                const auto target=child;bool inner{};
                const QString next=clearing?QString{}:QStringLiteral("Latest generated document");StreamReentry fixture{[&] { inner=view.set_document(next); }};
                fixture.inside_callback=inside;
                require(SetWindowSubclass(target,stream_reentry,44,reinterpret_cast<DWORD_PTR>(&fixture))!=FALSE,"Own stream boundary hook unavailable.");
                const auto outer=view.set_document(QStringLiteral("Superseded generated document"));RemoveWindowSubclass(target,stream_reentry,44);
                std::cout<<"{\"event\":\"native_reentrant_stream\",\"clear\":"<<(clearing?"true":"false")<<",\"inside_callback\":"<<(inside?"true":"false")<<",\"outer_committed\":"<<(outer?"true":"false")<<",\"inner_committed\":"<<(inner?"true":"false")<<",\"native_matches_latest\":"<<(native_text(child)==next?"true":"false")<<"}\n";
                require(fixture.entered && !fixture.threw && !outer && view.document()==next && native_text(child)==next,"A reentrant document request left superseded native text behind.");
            }
            ReadingView view({});const auto child=GetDlgItem(reinterpret_cast<HWND>(view.handle()),1001);unsigned changes{};StreamReentry burst;
            burst.action=[&] { ++changes;view.set_document(QStringLiteral("Generated update %1").arg(changes));if(changes<20)burst.entered=false; };
            require(SetWindowSubclass(child,stream_reentry,45,reinterpret_cast<DWORD_PTR>(&burst))!=FALSE,"Burst boundary hook unavailable.");
            require(!view.set_document(QStringLiteral("Initial generated update")),"Superseded burst reported a committed initial document.");
            require(until([&] { return changes==20 && !view.mutation_active() && view.document()==QStringLiteral("Generated update 20") && native_text(child)==view.document(); }),"Coalesced native document requests stopped progressing after their deferred boundary.");RemoveWindowSubclass(child,stream_reentry,45);
            std::cout<<"{\"event\":\"native_reentrant_burst\",\"passed\":true,\"requests\":"<<changes<<",\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-controller")) {
            for(const bool closing:{false,true}) {
                Shell shell(true);shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Controller fixture did not publish.");
                const auto root=reinterpret_cast<HWND>(shell.qualification_reading_window(true)),child=GetDlgItem(root,1001);const auto review=GetMenuItemID(GetSubMenu(GetMenu(root),0),1);
                StreamReentry fixture{[&] { SendMessageW(root,WM_COMMAND,review,0);if(closing)shell.close_overlay(); }};fixture.inside_callback=true;
                require(SetWindowSubclass(child,stream_reentry,46,reinterpret_cast<DWORD_PTR>(&fixture))!=FALSE,"Controller stream boundary hook unavailable.");shell.refresh();
                require(until([&] { return fixture.entered && (closing?!shell.qualification_session_open():shell.document().contains(QStringLiteral("Uncertain"))); }),"Reentrant controller update did not settle.");RemoveWindowSubclass(child,stream_reentry,46);
                std::cout<<"{\"event\":\"native_controller_case\",\"close\":"<<(closing?"true":"false")<<",\"stream_failures\":"<<shell.diagnostics().stream_failures<<",\"desktop_used\":false}\n";
                require(!fixture.threw && shell.diagnostics().stream_failures==0,"A deferred native update was misreported as a stream failure.");
                if(closing)require(!shell.has_snapshot() && shell.document().isEmpty() && native_text(child).isEmpty(),"A queued review update resurrected text after Close.");
                else require(shell.has_snapshot() && native_text(child).trimmed()==shell.document().trimmed(),"Review state and native text diverged after publication reentry.");
                require(!IsWindowVisible(root),"The controller fixture exposed its reading window.");shell.close_overlay();
            }
            std::cout<<"{\"event\":\"native_controller_reentry\",\"passed\":true,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-reflow")) {
            ReadingView view({});QString content;for(int i=0;i<50;++i)content+=QStringLiteral("Generated source paragraph %1: preserve this reading position.\n").arg(i);
            require(view.set_document(content),"Reflow fixture did not publish.");const auto root=reinterpret_cast<HWND>(view.handle()),child=GetDlgItem(root,1001);
            CHARRANGE selection{1141,1157};SendMessageW(child,EM_EXSETSEL,0,reinterpret_cast<LPARAM>(&selection));
            const auto source_offset=selection.cpMin;
            require(view.set_font(48,QStringLiteral("Segoe UI")),"Reflow fixture font failed.");SendMessageW(child,EM_EXGETSEL,0,reinterpret_cast<LPARAM>(&selection));
            const auto after=selection.cpMin;
            std::cout<<"{\"event\":\"native_reflow_position\",\"before\":"<<source_offset<<",\"after\":"<<after<<",\"desktop_used\":false}\n";
            require(after==source_offset && view.document()==content,"Font reflow moved the reading caret away from its source position.");
        } else if(scenario==QStringLiteral("native-readback-loss")) {
            ReadingView view({});const auto root=reinterpret_cast<HWND>(view.handle()),child=GetDlgItem(root,1001);
            require(SetWindowSubclass(child,discard_stream,45,0)!=FALSE,"The generated loss control could not install.");
            const auto okay=view.set_document(QStringLiteral("Generated full document.\nSecond retained line."));
            RemoveWindowSubclass(child,discard_stream,45);
            require(!okay && view.measurement().verification_failures==1 && view.document().isEmpty() && native_text(child).isEmpty(),"A successful stream with an empty native document was reported as committed.");
            require(!IsWindowVisible(root),"Readback-loss qualification exposed a window.");
            require(view.set_document(QStringLiteral("Generated retry document.")) && view.measurement().document_verified,"A readback failure prevented a clean retry.");
            std::cout<<"{\"event\":\"native_readback_loss\",\"passed\":true,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-blank-pages")) {
            ReadingView view({});require(view.set_font(72,QStringLiteral("Segoe UI")),"Blank-page fixture font failed.");
            Snapshot snapshot;snapshot.pages.push_back({{0,0,1280,720},{}});snapshot.pages.push_back({{-1280,0,1280,720},{}});const auto content=reading_text(snapshot,false);
            require(view.set_document(content),"Empty-monitor snapshot failed to publish.");
            require(native_text(GetDlgItem(reinterpret_cast<HWND>(view.handle()),1001))==content && !content.trimmed().isEmpty(),"An empty-monitor snapshot lost its readable labels.");
            require(view.document()==content,"Empty-monitor publication lost source content.");std::cout<<"{\"event\":\"native_empty_monitor_document\",\"passed\":true,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("native-contract")) {
            for(const auto [points,paragraphs,kind]:{std::tuple{12,1U,0U},std::tuple{12,3U,0U},std::tuple{12,10U,0U},std::tuple{12,100U,0U},std::tuple{48,100U,0U},std::tuple{72,100U,0U},std::tuple{12,16U,1U},std::tuple{48,16U,1U},std::tuple{72,2U,2U},std::tuple{36,1U,3U}}) {
                ReadingView view({});require(view.set_font(points,QStringLiteral("Segoe UI")),"Generated reading font failed.");
                if(kind)require(SetWindowPos(reinterpret_cast<HWND>(view.handle()),nullptr,0,0,560,440,SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER)!=FALSE,"Hidden generated viewport unavailable.");
                const auto expected=QString::fromStdWString(okuread::prototype::test::generated_reading_data(kind,paragraphs));
                require(view.set_document(expected) && view.measurement().document_verified && view.measurement().native_characters>0,"Generated document did not verify against its native control.");
                const auto window=reinterpret_cast<HWND>(view.handle());
                require(SetPropW(window,L"OkuReadPrototype.GeneratedReading",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId())))!=FALSE,"Generated document identity unavailable.");
                require(SetPropW(window,L"OkuReadPrototype.GeneratedParagraphs",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(paragraphs)))!=FALSE,"Generated paragraph count unavailable.");
                if(kind)require(SetPropW(window,L"OkuReadPrototype.GeneratedCase",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(kind)))!=FALSE,"Generated case identifier unavailable.");
                std::cout<<"{\"event\":\"native_contract_case\",\"paragraphs\":"<<paragraphs<<",\"font_points\":"<<points<<",\"case\":"<<kind<<"}\n";
                QProcess helper;helper.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));
                helper.setArguments({QStringLiteral("--generated-reading-contract"),QString::number(view.handle()),QString::number(GetCurrentProcessId())});
                helper.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });
                QByteArray pending;QJsonObject result;
                const auto receive=[&] {
                    pending+=helper.readAllStandardOutput();
                    while(pending.contains('\n')) {
                        const auto newline=pending.indexOf('\n');const auto frame=pending.left(newline);pending.remove(0,newline+1);std::cout<<frame.constData()<<'\n';
                        const auto data=QJsonDocument::fromJson(frame).object();
                        if(data.value("event")==QStringLiteral("generated_native_reading_contract"))result=data;
                    }
                };
                QObject::connect(&helper,&QProcess::readyReadStandardOutput,&app,receive);helper.start();
                require(until([&] { return helper.state()==QProcess::NotRunning; },15000),"Generated long document's UIA client exceeded its deadline.");receive();
                require(helper.exitCode()==0 && result.value("passed").toBool() && result.value("source_characters_covered").toInt()==expected.size(),"Continuous full-document navigation, bounds or selection failed.");
                const auto timing=view.measurement();std::cout<<"{\"event\":\"native_document_components\",\"font_points\":"<<points<<",\"paragraphs\":"<<paragraphs<<",\"total_stream_ms\":"<<timing.streaming_ms<<",\"initial_format_ms\":"<<timing.formatting_ms<<",\"desktop_used\":false}\n";
                require(!IsWindowVisible(window) && view.document()==expected,"Paging changed the snapshot or became visible.");
                require(native_text(GetDlgItem(window,1001))==expected,"Native reading text does not retain the full snapshot.");
                require(view.set_document({}) && view.document().isEmpty() && GetWindowTextLengthW(GetDlgItem(window,1001))==0,"Clear retained a reading document.");
            }
        } else if(scenario==QStringLiteral("native-revoke")) {
            auto view=std::make_unique<ReadingView>(ReadingView::Actions{});QString expected;for(int i=0;i<3;++i)expected+=QStringLiteral("Generated paragraph %1: Şehir 12345 😀.\n").arg(i);
            require(view->set_document(expected),"Native revocation fixture did not stream.");const auto root=reinterpret_cast<HWND>(view->handle());
            SetPropW(root,L"OkuReadPrototype.GeneratedReading",reinterpret_cast<HANDLE>(UINT_PTR(GetCurrentProcessId())));SetPropW(root,L"OkuReadPrototype.GeneratedParagraphs",reinterpret_cast<HANDLE>(UINT_PTR(3)));
            QProcess helper;helper.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));helper.setArguments({QStringLiteral("--generated-reading-revoke"),QString::number(view->handle()),QString::number(GetCurrentProcessId())});
            helper.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });QByteArray pending;bool cleared=false,destroyed=false,passed=false;
            const auto receive=[&] { pending+=helper.readAllStandardOutput();while(pending.contains('\n')) {
                const auto end=pending.indexOf('\n');const auto line=pending.left(end);pending.remove(0,end+1);std::cout<<line.constData()<<'\n';const auto data=QJsonDocument::fromJson(line).object();const auto event=data.value("event").toString();
                if(event==QStringLiteral("generated_reading_clear")) { cleared=view->set_document({});helper.write(cleared?"C":"F",1); }
                else if(event==QStringLiteral("generated_reading_destroy")) { view.reset();destroyed=!IsWindow(root);helper.write(destroyed?"D":"F",1); }
                else if(event==QStringLiteral("native_cached_range_revocations"))passed=data.value("passed").toBool() && data.value("revocations").toInt()==2;
            } };
            QObject::connect(&helper,&QProcess::readyReadStandardOutput,&app,receive);helper.start();require(until([&] { return helper.state()==QProcess::NotRunning; }),"Native cached-range client exceeded its deadline.");receive();require(helper.exitCode()==0 && cleared && destroyed && passed,"Native cached text survived Clear/destruction or returned an undefined lifetime error.");
        } else if(scenario==QStringLiteral("native-clusters")) {
            Shell shell(true);shell.qualification_diagnostics();require(shell.enable_on_screen_reading(true),"Cluster reading mode unavailable.");
            for(int cycle=0;cycle<3;++cycle) {
                shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Cluster shell did not publish its generated snapshot.");
                const auto state=shell.diagnostics();require(state.cluster_windows==2 && state.planned_words==2 && state.spatial_words==2 && state.cluster_omitted_words==0 && state.visual_failures==0,"The normal publication path did not create the two generated line clusters.");
                const auto roots=own_tagged_windows();unsigned clusters{};
                for(const auto identity:roots) { const auto hwnd=reinterpret_cast<HWND>(identity);if(!GetPropW(hwnd,L"OkuReadPrototype.SpatialOverlay"))continue;++clusters;RECT bounds{};require(GetWindowRect(hwnd,&bounds) && bounds.left>=17 && bounds.top>=19 && bounds.right<=657 && bounds.bottom<=499 && bounds.right-bounds.left<640 && bounds.bottom-bounds.top<480,"A shell cluster lost its original capture-space bounds."); }
                require(clusters==2 && shell.document().contains(QStringLiteral("Generated")) && shell.document().contains(QStringLiteral("Dialogue")),"Visual clustering discarded accepted document text.");
                shell.close_overlay();require(!shell.has_snapshot() && shell.document().isEmpty() && shell.diagnostics().cluster_windows==0,"Close retained a cluster or its snapshot.");
                for(const auto identity:roots) { const auto hwnd=reinterpret_cast<HWND>(identity);require(!GetPropW(hwnd,L"OkuReadPrototype.SpatialOverlay"),"Close retained a native cluster HWND."); }
            }
            FixtureFaults faults;faults.visual_failure=true;shell.fixture_faults(std::move(faults));shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Degraded cluster publication did not finish.");
            require(shell.diagnostics().visual_failures==1 && shell.diagnostics().cluster_windows==1 && shell.document().contains(QStringLiteral("Generated")) && shell.document().contains(QStringLiteral("Dialogue")),"One failed cluster discarded another cluster or the full document.");shell.close_overlay();
            std::cout<<"{\"event\":\"shell_cluster_lifecycle\",\"passed\":true,\"cycles\":3,\"expected_clusters\":2,\"isolated_visual_failure\":true,\"text_saved\":false}\n";
        } else if(scenario==QStringLiteral("diagnostics")) {
            Shell shell(true);shell.qualification_diagnostics();shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Generated diagnostic snapshot not ready.");
            QProcess observer;observer.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_lifecycle.exe"));observer.setArguments({QString::number(GetCurrentProcessId()),QStringLiteral("800")});
            observer.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });observer.start();
            require(until([&] { return observer.state()==QProcess::NotRunning; },3000),"Independent own-window observer exceeded its deadline.");
            const auto output=observer.readAllStandardOutput();bool kind{},heartbeat{},final{};unsigned rows{};
            for(const auto& frame:output.split('\n')) { const auto data=QJsonDocument::fromJson(frame).object();if(data.isEmpty())continue;++rows;
                if(data.value("event")==QStringLiteral("own_window")) { kind=kind || data.value("kind").toInt()==1;heartbeat=heartbeat || data.value("heartbeat_ms").toDouble()>0;require(!data.value("visible").toBool(),"Observer test exposed a desktop window."); }
                else if(data.value("event")==QStringLiteral("own_lifecycle_result"))final=data.value("samples").toInt()>=2 && !data.value("process_exited").toBool();
            }
            require(observer.exitCode()==124 && kind && heartbeat && final,"Own-window classes, heartbeat or external deadline were not recorded.");shell.close_overlay();
            std::cout<<"{\"event\":\"own_window_diagnostics\",\"passed\":true,\"numeric_rows\":"<<rows<<",\"text_saved\":false,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("lifecycle")) {
            const auto baseline=own_tagged_windows();
            for(int cycle=0;cycle<3;++cycle) {
                HANDLE worker{};
                { Shell shell(true);shell.qualification_diagnostics();shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Lifecycle snapshot did not arrive.");
                    const auto roots=own_tagged_windows();require(roots.size()>baseline.size(),"Lifecycle inventory did not find its own windows.");
                    shell.close_overlay();const auto closed=own_tagged_windows();require(closed.size()==baseline.size()+3,"Close left unexpected tagged top-level windows.");
                    shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Lifecycle reopen did not publish.");
                    worker=OpenProcess(SYNCHRONIZE,FALSE,shell.qualification_worker_pid());require(worker!=nullptr,"Lifecycle worker identity could not be pinned.");shell.close_overlay();
                    if(cycle==0) { Sleep(3300);require(WaitForSingleObject(worker,0)==WAIT_TIMEOUT && shell.diagnostics().worker_deadline_terminations==0,"Close killed the idle warm worker."); }
                }
                const auto ended=WaitForSingleObject(worker,500);CloseHandle(worker);require(ended==WAIT_OBJECT_0 && own_tagged_windows()==baseline,"Destruction left a worker or native window behind.");
            }
            std::cout<<"{\"event\":\"repeated_native_lifecycle\",\"passed\":true,\"cycles\":3,\"idle_worker_preserved\":true,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("paint"))native_paint();
        else if(scenario==QStringLiteral("refresh-close") || scenario==QStringLiteral("refresh-refresh") || scenario==QStringLiteral("start-close")) {
            for(const bool warm:{false,true}) {
                Shell shell(true);if(warm) { shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Warm reentry fixture did not publish."); }
                bool injected=false;FixtureFaults faults;
                auto action=[&] { injected=true;if(scenario==QStringLiteral("refresh-refresh"))shell.refresh();else shell.close_overlay(); };
                if(scenario==QStringLiteral("start-close"))faults.before_dispatch=action;else faults.before_clear=action;
                shell.fixture_faults(std::move(faults));shell.refresh();require(injected,"The refresh/start boundary was not exercised.");
                if(scenario==QStringLiteral("refresh-refresh")) {
                    require(until([&] { return shell.has_snapshot(); }),"The superseding Refresh did not start after unsent retirement.");
                    require(shell.qualification_snapshot()->token.request==(warm?3U:2U),"The superseded Refresh committed its retired request.");
                } else {
                    require(!shell.qualification_session_open() && !shell.has_snapshot() && shell.document().isEmpty(),"Refresh/start resurrected an overlay after Close.");
                    if(!warm)require(!shell.worker_running(),"A cold request started a worker after Close revoked it.");
                    shell.refresh();require(until([&] { return shell.has_snapshot(); }),"An unsent request prevented reopening after Close.");
                }
                shell.close_overlay();
            }
            std::cout<<"{\"event\":\"refresh_start_reentry\",\"passed\":true,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("invalid-result")) {
            Shell shell(true);FixtureFaults faults;faults.invalid_result=true;shell.fixture_faults(std::move(faults));shell.refresh();
            require(until([&] { return shell.diagnostics().protocol_failures==1 && !shell.worker_running(); }),"A malformed generated result was not rejected and drained.");
            const auto failed=shell.diagnostics();
            require(!shell.has_snapshot() && shell.document().isEmpty() && !shell.qualification_session_open() && failed.accepted_results==0 && failed.publication_failures==0 && failed.last_failure_stage==2 && failed.last_failure_code==5 && failed.last_failure_offset>0 && failed.last_failure_bytes>failed.last_failure_offset && shell.status().contains(QStringLiteral("decoded safely")),"Malformed payload diagnostics confused decoding with publication or accepted unsafe text.");
            shell.fixture_faults({});shell.refresh();require(until([&] { return shell.has_snapshot(); }),"A clean worker could not recover after a malformed result.");shell.close_overlay();
            std::cout<<"{\"event\":\"generated_snapshot_rejection\",\"passed\":true,\"stage\":"<<failed.last_failure_stage<<",\"code\":"<<failed.last_failure_code<<",\"text_saved\":false,\"desktop_used\":false}\n";
        } else if(scenario==QStringLiteral("callback")) {
            ReadingView view({[] { throw std::runtime_error("Generated native action failure."); },{},{},{},{}});const auto root=reinterpret_cast<HWND>(view.handle());
            const auto command=GetMenuItemID(GetSubMenu(GetMenu(root),0),0);SendMessageW(root,WM_COMMAND,command,0);
            require(view.measurement().callback_failures==1 && view.contract(),"An exception escaped or broke the native callback boundary.");
            view.fixture_fail_next_stream();require(!view.set_document(QStringLiteral("Generated stream failure")) && view.document().isEmpty(),"Failed stream was exposed as successful text.");
            require(view.set_document(QStringLiteral("Generated recovery")) && !view.document().isEmpty(),"Native stream could not recover after failure.");
        } else if(scenario==QStringLiteral("visual") || scenario==QStringLiteral("stream") || scenario==QStringLiteral("publication") || scenario==QStringLiteral("reentrant-close") || scenario==QStringLiteral("reentrant-refresh") || scenario==QStringLiteral("clear-failure") || scenario==QStringLiteral("deadline") || scenario==QStringLiteral("announcements") || scenario==QStringLiteral("quit")) {
            Shell shell(true);FixtureFaults faults;bool injected=false;okuread::RequestToken retired{};
            if(scenario==QStringLiteral("visual"))faults.visual_failure=true;
            if(scenario==QStringLiteral("stream"))faults.stream_failure=true;
            if(scenario==QStringLiteral("publication"))faults.during_publication=[] { throw std::runtime_error("Generated publication failure."); };
            if(scenario==QStringLiteral("reentrant-close"))faults.during_publication=[&] { injected=true;shell.close_overlay(); };
            if(scenario==QStringLiteral("reentrant-refresh"))faults.during_publication=[&] { injected=true;retired=shell.qualification_snapshot()->token;shell.refresh(); };
            if(scenario==QStringLiteral("deadline"))shell.fixture_worker_stalls(true);
            shell.fixture_faults(std::move(faults));shell.refresh();
            if(scenario==QStringLiteral("reentrant-close")) {
                require(until([&] { return injected && !shell.qualification_session_open(); }),"Publication did not exercise reentrant Close.");
                require(!shell.has_snapshot() && shell.document().isEmpty(),"Publication resurrected text after reentrant Close.");shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Reopen failed after reentrant Close.");
            } else if(scenario==QStringLiteral("deadline")) {
                require(until([&] { return shell.status().contains(QStringLiteral("entered the stall fixture")); }),"Stalled generated worker not ready.");
                const auto worker=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,shell.qualification_worker_pid());require(worker!=nullptr,"Own stalled worker could not be pinned.");bool stopped_while_ui_blocked=false;
                FixtureFaults blocked;blocked.before_clear=[&] { Sleep(3800);stopped_while_ui_blocked=WaitForSingleObject(worker,0)==WAIT_OBJECT_0; };shell.fixture_faults(std::move(blocked));shell.close_overlay();CloseHandle(worker);
                require(stopped_while_ui_blocked && shell.diagnostics().worker_deadline_terminations==1,"The worker deadline depended on GUI event delivery.");
                require(until([&] { return !shell.worker_running(); }),"Stopped worker did not retire after the GUI resumed.");
                require(!shell.has_snapshot() && shell.document().isEmpty(),"A blocked clear retained the snapshot.");
            } else {
                require(until([&] { return shell.has_snapshot(); }),"Generated review snapshot not ready.");
                if(scenario==QStringLiteral("publication")) {
                    const auto failure=shell.diagnostics();
                    require(shell.qualification_session_open() && shell.document().contains(QStringLiteral("Dialogue")) && shell.status().contains(QStringLiteral("retained")) && !shell.status().contains(QStringLiteral("invalid")) && failure.accepted_results==1 && failure.result_words==4 && failure.drawable_words==2 && failure.protocol_failures==0 && failure.publication_failures==1 && failure.last_failure_stage==4,"A publication exception erased or misclassified the accepted reading snapshot.");
                    shell.refresh();require(until([&] { return shell.diagnostics().accepted_results==2; }) && shell.document().contains(QStringLiteral("Dialogue")),"Refresh did not recover after a retained publication failure.");
                }
                if(scenario==QStringLiteral("visual"))require(shell.diagnostics().visual_failures==1 && shell.document().contains(QStringLiteral("Dialogue")) && !shell.status().contains(QStringLiteral("invalid")),"A visual failure erased or misdiagnosed valid reading text.");
                if(scenario==QStringLiteral("stream")) { require(shell.diagnostics().stream_failures==1 && shell.document().isEmpty() && shell.status().contains(QStringLiteral("retained")),"Native document failure discarded its accepted snapshot.");require(shell.fixture_retry_document() && shell.document().contains(QStringLiteral("Dialogue")),"A retained document could not be retried."); }
                if(scenario==QStringLiteral("reentrant-refresh"))require(injected && shell.qualification_snapshot()->token!=retired,"Reentrant Refresh published the retired generation.");
                if(scenario==QStringLiteral("announcements"))require(shell.diagnostics().progress_messages>=20 && shell.diagnostics().announcements<=3,"Worker progress flooded accessibility announcements.");
                if(scenario==QStringLiteral("clear-failure")) { FixtureFaults broken;broken.before_clear=[] { throw std::runtime_error("Generated clear failure."); };broken.announcement_failure=true;shell.fixture_faults(std::move(broken));shell.close_overlay();require(!shell.has_snapshot() && shell.document().isEmpty(),"Close exception retained recognized text."); }
                if(scenario==QStringLiteral("quit")) { QTimer::singleShot(0,&app,[&] { shell.quit(); });app.exec();require(!shell.worker_running(),"Normal Quit left its worker alive."); }
            }
            const auto measured=shell.diagnostics();std::cout<<"{\"event\":\"review_components\",\"announcements\":"<<measured.announcements<<",\"progress_messages\":"<<measured.progress_messages<<",\"stream_ms\":"<<measured.reading.streaming_ms<<",\"format_ms\":"<<measured.reading.formatting_ms<<",\"publish_ms\":"<<measured.publication_ms<<",\"close_hide_ms\":"<<measured.close_hide_ms<<",\"deadline_terminations\":"<<measured.worker_deadline_terminations<<"}\n";
            shell.close_overlay();require(!shell.has_snapshot() && shell.document().isEmpty(),"Final Close retained text.");
        }
        else if(scenario==QStringLiteral("power")) {
            Shell shell(true);shell.refresh();require(until([&] { return shell.has_snapshot(); }),"Generated snapshot not ready.");
            const auto expected=shell.document();MSG message{};message.message=WM_POWERBROADCAST;message.wParam=PBT_APMPOWERSTATUSCHANGE;qintptr ignored{};
            shell.nativeEventFilter({},&message,&ignored);require(shell.has_snapshot() && shell.document()==expected,"Routine power status destroyed the retained document.");
            message.wParam=PBT_POWERSETTINGCHANGE;shell.nativeEventFilter({},&message,&ignored);require(shell.document()==expected,"Routine power setting destroyed the retained document.");
            message.wParam=PBT_APMSUSPEND;shell.nativeEventFilter({},&message,&ignored);require(!shell.has_snapshot() && shell.document().isEmpty(),"Suspend retained snapshot authority.");shell.close_overlay();
        } else {
            Canvas canvas;generated_canvas(canvas);auto* root=QAccessible::queryAccessibleInterface(&canvas);const auto lines=documents(root);
            if(scenario==QStringLiteral("tree")) {
                require(root && root->role()==QAccessible::Window && !root->textInterface(),"Spatial text is attached to the top-level window instead of child Documents.");
                require(lines.size()==3,"Each generated line must have a discoverable Document child.");
                for(auto* line:lines)require(line->parent()==root && line->role()==QAccessible::Document,"Document parentage is inconsistent.");
            } else if(scenario==QStringLiteral("selection")) {
                require(!lines.empty(),"No accessible generated document.");auto* text=lines.front()->textInterface();text->addSelection(1,3);int begin=-1,end=-1;text->selection(0,&begin,&end);
                require(text->selectionCount()==1 && begin==1 && end==3 && text->cursorPosition()==3,"Selection succeeded without changing the exposed selection/caret.");
                text->setSelection(0,0,2);text->selection(0,&begin,&end);require(begin==0 && end==2,"Selection replacement did not round-trip.");
                text->setCursorPosition(4);require(text->cursorPosition()==4,"Caret movement did not round-trip.");text->removeSelection(0);require(text->selectionCount()==0,"Removing a selection retained it.");
            } else if(scenario==QStringLiteral("lines")) {
                QStringList content;unsigned visited{};
                for(auto* line:lines) {
                    auto* text=line->textInterface();content.push_back(text->text(0,-1));int begin=-1,end=-1;text->textAtOffset(0,QAccessible::LineBoundary,&begin,&end);
                    for(int guard=0;guard<=text->characterCount() && begin>=0 && end>=0;++guard) { require(end>begin,"A generated visible line has an empty range.");++visited;if(end>=text->characterCount())break;text->textAfterOffset(end+1,QAccessible::LineBoundary,&begin,&end); }
                }
                require(content.join(QChar('\n'))==canvas.spatial.text,"Child documents lost or reordered generated snapshot text.");
                require(visited==3,"The installed Windows-provider boundary sequence skips generated lines.");
            } else throw std::runtime_error("Unknown review regression scenario.");
        }
        std::cout<<"{\"event\":\"review_regression\",\"passed\":true,\"desktop_used\":false}\n";return 0;
    }catch(const std::exception& error) { std::cerr<<error.what()<<'\n';return 1; }
}
