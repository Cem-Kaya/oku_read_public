// Generated data only. Every HWND and UIA client stays on a verified private
// non-input desktop. Memory rendering is an oracle, never a scanout claim.
#include "overlay_canvas.hpp"
#include "overlay_clusters.hpp"
#include "isolated_desktop.hpp"
#include <windows.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QProcess>
#include <QTimer>
#include <iostream>
#include <functional>
#include <set>

int overlay_factor_client(unsigned long fixture);
namespace {
using namespace okuread::prototype;
void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
bool until(const std::function<bool()>& ready,int timeout=8000) {
    QElapsedTimer clock;clock.start();while(!ready() && clock.elapsed()<timeout) { QEventLoop loop;QTimer::singleShot(5,&loop,&QEventLoop::quit);loop.exec(); }return ready();
}
SnapshotWord word(QString text,float x,float y,unsigned line,float width=100) {
    SnapshotWord w;w.text=std::move(text);w.quad={x,y,x+width,y+2,x+width-2,y+32,x-2,y+30};w.confidence=.99F;w.ink_fitted=true;w.line=line;w.has_colors=true;w.colors={Qt::black,QColor(170,240,220)};return w;
}
SnapshotPage fixture() {
    SnapshotPage page;page.desktop={-2131,-937,1200,700};
    page.words={word(QStringLiteral("Alpha"),40,40,0),word(QStringLiteral("Bravo"),162,42,0),word(QStringLiteral("Charlie"),800,40,0),
        word(QStringLiteral("Delta"),40,140,1),word(QStringLiteral("Echo"),162,142,1),word(QStringLiteral("Foxtrot"),40,240,2)};
    auto uncertain=word(QStringLiteral("Hidden"),500,320,3);uncertain.confidence=.2F;page.words.push_back(uncertain);return page;
}
void geometry() {
    const auto page=fixture();const auto full=build_render_plan(page,QApplication::palette());require(full.complete,"Generated cluster plan exceeded the layout budget.");
    ClusterBudget budget;const auto split=build_overlay_clusters(page,full,budget);require(split.clusters.size()==4 && split.omitted_words==0,"Nearby words or separate columns were grouped incorrectly.");
    std::set<size_t> visited;QImage original(page.desktop.width,page.desktop.height,QImage::Format_ARGB32_Premultiplied),composed(original.size(),original.format());original.fill(Qt::transparent);composed.fill(Qt::transparent);
    { QPainter painter(&original);full.paint(painter); }
    for(const auto& cluster:split.clusters) {
        require(cluster.page.words.size()==cluster.plan.glyphs.size() && !cluster.page.words.empty(),"Cluster word/glyph indices diverged.");
        const QPoint shift(cluster.page.desktop.x-page.desktop.x,cluster.page.desktop.y-page.desktop.y);
        require(cluster.page.desktop.width<page.desktop.width && cluster.page.desktop.height<page.desktop.height,"A cluster retained the full-monitor surface.");
        require(cluster.plan.shaped_words==0 && cluster.plan.shape_cache_hits==0,"Cluster creation repeated font layout.");
        for(size_t n=0;n<cluster.source_indices.size();++n) {
            const auto i=cluster.source_indices[n];require(visited.insert(i).second,"A word was painted by multiple cluster windows.");
            const auto& a=full.glyphs[i];const auto& b=cluster.plan.glyphs[n];
            require(a.path==b.path && a.character_ink==b.character_ink && a.colors.foreground==b.colors.foreground && a.colors.background==b.colors.background,"Clustering changed cached glyphs or source colours.");
            for(const auto& corner:QPolygonF(a.path.boundingRect()))require(QLineF(a.to_source.map(corner),b.to_source.map(corner)+shift).length()<1e-6,"Cluster projection moved a glyph from its original desktop position.");
            for(size_t k=0;k<8;k+=2)require(std::abs(cluster.page.words[n].quad[k]+shift.x()-page.words[i].quad[k])<.001 && std::abs(cluster.page.words[n].quad[k+1]+shift.y()-page.words[i].quad[k+1])<.001,"Cluster source quad moved.");
        }
        QImage tile(cluster.page.desktop.width,cluster.page.desktop.height,original.format());tile.fill(Qt::transparent);{ QPainter painter(&tile);cluster.plan.paint(painter); }
        QPainter painter(&composed);painter.drawImage(shift,tile);
    }
    require(visited.size()==6 && !visited.contains(6),"An uncertain word reached a cluster.");
    require(original==composed,"Cluster memory composition changed pixels from the global protected rendering plan.");
    auto protected_plan=full;protected_plan.clip={};ClusterBudget protected_budget;require(build_overlay_clusters(page,protected_plan,protected_budget).clusters.empty(),"Clustering resurrected protected source ink.");
    ClusterBudget one{1,32ULL*1024*1024};const auto limited=build_overlay_clusters(page,full,one);require(limited.clusters.size()==1 && limited.omitted_words==4 && one.windows==0,"Window budget was not enforced.");
    require(build_overlay_clusters(page,full,one).clusters.empty(),"Window budget reset on the next monitor.");
    ClusterBudget zero{128,0};const auto no_pixels=build_overlay_clusters(page,full,zero);require(no_pixels.clusters.empty() && no_pixels.omitted_words==6,"Pixel budget was not enforced.");
    unsigned shapes{};
    for(const auto size:{QSize(320,900),QSize(900,320),QSize(5120,1440),QSize(1440,5120)}) {
        SnapshotPage shaped;shaped.desktop={-size.width()-19,-513,size.width(),size.height()};shaped.words={word(QStringLiteral("Shape"),20,20,0)};
        const auto plan=build_render_plan(shaped,QApplication::palette());ClusterBudget cap;const auto clusters=build_overlay_clusters(shaped,plan,cap);require(clusters.clusters.size()==1,"A portrait or wide display lost its cluster.");
        require(clusters.clusters[0].page.desktop.x<0 && clusters.clusters[0].page.desktop.y<0,"Negative monitor origin was discarded.");++shapes;
    }
    SnapshotPage dense;dense.desktop={0,0,5120,1440};for(unsigned i=0;i<500;++i)dense.words.push_back(word(QStringLiteral("Reading"),4+200.F*(i%25),4+65.F*(i/25),i/25,175));
    const auto dense_plan=build_render_plan(dense,QApplication::palette());ClusterBudget cap;const auto dense_split=build_overlay_clusters(dense,dense_plan,cap);
    require(dense_plan.complete && dense_split.clusters.size()==20 && !dense_split.omitted_words,"Dense text did not coalesce into bounded line clusters.");
    std::cout<<"{\"event\":\"cluster_geometry\",\"passed\":true,\"words\":6,\"clusters\":4,\"pixel_equality\":true,\"protection_negative\":true,\"budget_negative\":true,\"display_shapes\":"<<shapes<<",\"dense_words\":500,\"dense_clusters\":20,\"partition_ms\":"<<dense_split.preparation_ms<<",\"images_saved\":false}\n";
}
LRESULT CALLBACK source_proc(HWND hwnd,UINT message,WPARAM w,LPARAM l) { if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;return DefWindowProcW(hwnd,message,w,l); }
struct Source {
    HWND window{};
    explicit Source(const QRect& bounds) {
        WNDCLASSW type{};type.lpfnWndProc=source_proc;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OkuReadClusterSource";RegisterClassW(&type);
        window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,type.lpszClassName,L"",WS_POPUP,bounds.x(),bounds.y(),bounds.width(),bounds.height(),nullptr,nullptr,type.hInstance,nullptr);require(window!=nullptr,"Generated source HWND unavailable.");ShowWindow(window,SW_SHOWNOACTIVATE);
    }
    ~Source() { if(window)DestroyWindow(window); }
};
struct Client {
    QProcess process;QByteArray buffer;
    Client() {
        process.setProgram(QCoreApplication::applicationFilePath());process.setArguments({QStringLiteral("--client"),QString::number(GetCurrentProcessId())});process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });process.start();require(process.waitForStarted(2000),"Cluster UIA client could not start.");require(line()=="READY","Cluster UIA client did not initialize.");
    }
    ~Client() { if(process.state()!=QProcess::NotRunning) { process.write("QUIT\n");if(!process.waitForFinished(2000)) { process.kill();process.waitForFinished(1000); } } }
    QByteArray line() { require(until([&] { buffer+=process.readAllStandardOutput();return buffer.contains('\n') || process.state()==QProcess::NotRunning; }),"Cluster UIA client timed out.");const auto end=buffer.indexOf('\n');require(end>=0,"Cluster UIA client exited without a result.");const auto value=buffer.left(end).trimmed();buffer.remove(0,end+1);return value; }
};
void verify_memory_paint(Canvas& canvas) {
    const auto window=reinterpret_cast<HWND>(canvas.winId());RECT rect{};require(GetWindowRect(window,&rect)!=FALSE,"Cluster memory-paint bounds unavailable.");
    const int width=rect.right-rect.left,height=rect.bottom-rect.top;
    BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),width,-height,1,32,BI_RGB};void* pixels{};
    const auto dc=CreateCompatibleDC(nullptr);const auto bitmap=dc?CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0):nullptr;
    if(!dc || !bitmap) { if(dc)DeleteDC(dc);throw std::runtime_error("Cluster memory-paint surface unavailable."); }
    const auto old=SelectObject(dc,bitmap);std::fill_n(static_cast<DWORD*>(pixels),static_cast<size_t>(width)*height,0xff7f007fU);
    const bool printed=PrintWindow(window,dc,PW_RENDERFULLCONTENT)!=FALSE;GdiFlush();unsigned plate{},ink{};const auto color=canvas.plan.glyphs.front().colors.background;
    for(size_t i=0;i<static_cast<size_t>(width)*height;++i) { const auto rgb=static_cast<DWORD*>(pixels)[i];const auto r=static_cast<int>((rgb>>16)&255),g=static_cast<int>((rgb>>8)&255),b=static_cast<int>(rgb&255);plate+=std::abs(r-color.red())<4 && std::abs(g-color.green())<4 && std::abs(b-color.blue())<4;ink+=r<64 && g<64 && b<64; }
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
    std::cout<<"{\"event\":\"cluster_memory_paint\",\"printed\":"<<(printed?"true":"false")<<",\"plate_pixels\":"<<plate<<",\"ink_pixels\":"<<ink<<"}\n";
    require(printed && plate>20 && ink>10,"The generated cluster's native memory rendering lacks source-colour plates or text ink.");
}
void native(bool negative) {
    auto page=fixture();MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor)!=FALSE,"Private fixture monitor geometry unavailable.");
    page.desktop.x=negative?-913:monitor.rcWork.left+30;page.desktop.y=negative?-517:monitor.rcWork.top+30;
    Source source(QRect(page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height));Client client;unsigned cases{},points{};QElapsedTimer creation;double create_ms{};
    const auto plan=build_render_plan(page,QApplication::palette());
    for(const bool reading:{false,true,true}) {
        ClusterBudget cap;const auto split=build_overlay_clusters(page,plan,cap);
        for(const auto& cluster:split.clusters) {
            creation.start();auto canvas=std::make_unique<Canvas>(Canvas::Surface::shaped_plates);canvas->reading_target=reading;require(canvas->prepare(cluster.page,cluster.plan) && canvas->position_native(),"Cluster preparation or capture policy failed.");canvas->show();require(canvas->position_native(),"Cluster native positioning failed.");QCoreApplication::processEvents();
            const auto hwnd=reinterpret_cast<HWND>(canvas->winId());RECT actual{};require(GetWindowRect(hwnd,&actual)!=FALSE,"Cluster native bounds unavailable.");
            const auto& expected=cluster.page.desktop;
            WINDOWPOS proposed{hwnd,nullptr,123,456,789,345,SWP_NOZORDER|SWP_NOACTIVATE};SendMessageW(hwnd,WM_WINDOWPOSCHANGING,0,reinterpret_cast<LPARAM>(&proposed));
            require(proposed.x==expected.x && proposed.y==expected.y && proposed.cx==expected.width && proposed.cy==expected.height,"The native physical-position guard did not handle WINDOWPOS.");
            std::cout<<"{\"event\":\"cluster_bounds\",\"case\":"<<cases<<",\"expected\":["<<expected.x<<','<<expected.y<<','<<expected.width<<','<<expected.height<<"],\"actual\":["<<actual.left<<','<<actual.top<<','<<actual.right-actual.left<<','<<actual.bottom-actual.top<<"]}\n";
            require(actual.left==expected.x && actual.top==expected.y && actual.right-actual.left==expected.width && actual.bottom-actual.top==expected.height,"Native cluster window moved from its physical source coordinates.");
            // Toggle both ways before discovery. Re-fetch HWND after Qt flags.
            require(canvas->set_reading_target(!reading) && canvas->set_reading_target(reading),"Cluster reading toggle failed.");QCoreApplication::processEvents();
            require(canvas->windowFlags().testFlag(Qt::WindowTransparentForInput)==!reading,"Qt cluster input policy diverged.");
            const auto window=reinterpret_cast<HWND>(canvas->winId());DWORD affinity{};require(GetWindowDisplayAffinity(window,&affinity) && affinity==WDA_EXCLUDEFROMCAPTURE,"Cluster toggle lost capture exclusion.");
            require(SetWindowDisplayAffinity(window,WDA_NONE)!=FALSE,"Generated-only testing affinity unavailable.");
            create_ms+=creation.nsecsElapsed()/1e6;
            require(until([&] { return canvas->presentation().paint_events>0; }),"Cluster never dispatched a paint event.");
            // Allow the private backing store to flush after the affinity
            // transition before asking Windows for its memory representation.
            QEventLoop settled;QTimer::singleShot(100,&settled,&QEventLoop::quit);settled.exec();
            verify_memory_paint(*canvas);
            require(SetPropW(window,L"OkuReadFactor.Cell",reinterpret_cast<HANDLE>(UINT_PTR(GetCurrentProcessId())))!=FALSE,"Generated cluster identity unavailable.");
            const auto& first=page.words[cluster.source_indices.front()];const auto first_box=first.bounds().toAlignedRect().translated(page.desktop.x,page.desktop.y);
            require(canvas->exclude_own_windows({first_box.adjusted(-10,-10,10,10)}),"Cluster own-window clipping failed.");
            const auto blocked=first_box.center();require(!canvas->accessible_document_at(QPoint(blocked)),"Own-window hole remained accessible.");
            require(GetAncestor(WindowFromPoint({blocked.x(),blocked.y()}),GA_ROOT)==source.window,"Own-window hole swallowed a source click.");require(canvas->exclude_own_windows({}),"Cluster own-window clipping could not restore.");
            QByteArray words,word_points;for(size_t n=0;n<cluster.source_indices.size();++n) {
                const auto& w=page.words[cluster.source_indices[n]];if(n) { words+=' ';word_points+=';'; }
                words+=w.text.toUtf8();const auto p=w.bounds().center().toPoint()+QPoint(page.desktop.x,page.desktop.y);
                word_points+=QByteArray::number(p.x())+','+QByteArray::number(p.y())+",0";
            }
            const auto gap=QPoint(expected.x-2,expected.y-2);const auto id=QByteArray::number(cases);
            client.process.write("CELL\t"+id+'\t'+QByteArray::number(reinterpret_cast<quintptr>(window))+'\t'+QByteArray::number(reinterpret_cast<quintptr>(source.window))+'\t'+QByteArray::number(gap.x())+'\t'+QByteArray::number(gap.y())+'\t'+words+'\t'+word_points+'\n');
            require(client.line()=="HELD\t"+id,"Cluster UIA client did not retain a range.");canvas.reset();client.process.write("CLOSED\t"+id+'\n');const auto receipt=client.line();require(receipt.startsWith("RESULT\t"),"Cluster UIA result missing.");
            const auto result=QJsonDocument::fromJson(receipt.mid(7)).object();const auto n=[&](const char* key) { return result[QLatin1String(key)].toInt(); };const auto b=[&](const char* key) { return result[QLatin1String(key)].toBool(); };const auto count=static_cast<int>(cluster.source_indices.size());
            std::cout<<"{\"event\":\"cluster_uia\",\"reading\":"<<(reading?"true":"false")<<",\"result\":"<<QJsonDocument(result).toJson(QJsonDocument::Compact).constData()<<"}\n";
            require(result[QStringLiteral("error")].toDouble(-1)==0 && n("documents_found")==1 && n("documents_exact")==1 && n("root_type")==50032 && !b("root_text_pattern") && b("words_ok") && b("lines_ok") && n("point_word_matches")==count && n("document_rects_cover_points")==count && b("selection_ok") && b("retained_unavailable_after_close") && !b("stale_document_at_point_after_close"),"Cluster text, traversal, geometry, selection or Close revocation failed.");
            require(n("element_own_text")== (reading?count:0) && n("element_text_exact")== (reading?count:0) && n("hit_own")== (reading?count:0) && n("hit_source")== (reading?0:count) && !b("gap_hit_own"),"Cluster global discovery does not match its click-through policy.");
            points+=static_cast<unsigned>(count);++cases;
        }
    }
    std::cout<<"{\"event\":\"cluster_native\",\"passed\":true,\"cases\":"<<cases<<",\"word_points\":"<<points<<",\"create_configure_ms\":"<<create_ms<<",\"negative_origin\":"<<(negative?"true":"false")<<",\"scanout_verified\":false,\"speech_verified\":false}\n";
}
}
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    if(argc==3 && std::string_view(argv[1])=="--client")return overlay_factor_client(std::stoul(argv[2]));
    const auto mode=argc==2?std::string_view(argv[1]):std::string_view{};qputenv("QT_QPA_PLATFORM",mode=="geometry"?"offscreen":"windows");QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    try { prepare_render_fonts();if(mode=="geometry")geometry();else if(mode=="native" || mode=="negative")native(mode=="negative");else return 2;return 0; }
    catch(const std::exception& error) { std::cerr<<error.what()<<'\n';return 1; }
}
