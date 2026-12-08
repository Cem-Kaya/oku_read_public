// Generated-only S12 probe: compare accessibility discovery with native
// click-through, without reading desktop pixels, moving the pointer or input.
#include <windows.h>
#include "overlay_canvas.hpp"
#include "isolated_desktop.hpp"
#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QProcess>
#include <QScreen>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <vector>
#include <iostream>

int main(int argc,char** argv) {
    bool hidden=false,solid=false,spatial=false,reserved=false,cross=false,revoke=false,load=false,negative=false;
    for(int i=1;i<argc;++i) { const std::string_view flag(argv[i]);if(flag=="--hidden")hidden=true;else if(flag=="--hidden-reading-target") { hidden=true;solid=true; }else if(flag=="--reading-target")solid=true;else if(flag=="--spatial")spatial=true;else if(flag=="--cross-process-source")cross=true;else if(flag=="--revoke-check")revoke=true;else if(flag=="--load-check") { revoke=true;load=true; }else if(flag=="--negative-origin")negative=true;else if(flag=="--desktop-reserved")reserved=true;else return 77; }
    if(!hidden && !reserved)return 77;
    if(hidden && !okuread::prototype::on_isolated_test_desktop())return 77;
    qputenv("QT_QPA_PLATFORM","windows");QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    const auto job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) { if(job)CloseHandle(job);return 1; }
    std::vector<std::unique_ptr<QWidget>> sources;std::vector<std::unique_ptr<QWidget>> overlays;
    for(auto* screen:QGuiApplication::screens()) {
        auto source=std::make_unique<QWidget>(nullptr,Qt::Window|Qt::WindowStaysOnTopHint);source->setWindowTitle(QStringLiteral("OkuRead generated accessibility check"));source->setAttribute(Qt::WA_ShowWithoutActivating);
        auto* layout=new QVBoxLayout(source.get());layout->addWidget(new QLabel(QStringLiteral("Generated source beneath the overlay")));
        auto* close=new QPushButton(QStringLiteral("Close test"));layout->addWidget(close);QObject::connect(close,&QPushButton::clicked,&app,&QCoreApplication::quit);
        const auto area=screen->availableGeometry();const auto hint=source->sizeHint().expandedTo(QSize(400,180)).boundedTo(area.size());source->resize(hint);source->move(area.center()-QPoint(hint.width()/2,hint.height()/2));
        if(hidden || cross)source->setAttribute(Qt::WA_DontShowOnScreen);source->show();
        if(spatial) {
            using namespace okuread::prototype;RECT rectangle{};const auto sw=reinterpret_cast<HWND>(source->winId());if(!GetWindowRect(sw,&rectangle))return 1;
            if(negative)OffsetRect(&rectangle,-913-rectangle.left,-517-rectangle.top);
            auto overlay=std::make_unique<Canvas>();overlay->page.desktop={rectangle.left,rectangle.top,rectangle.right-rectangle.left,rectangle.bottom-rectangle.top};
            const QStringList words{QStringLiteral("Alpha"),QStringLiteral("Beta"),QStringLiteral("Gamma"),QStringLiteral("Delta"),QStringLiteral("Epsilon"),QStringLiteral("Zeta")};
            for(unsigned i=0;i<6;++i) { SnapshotWord word;word.text=words[i];word.line=i/2;const float x=12+150.F*(i%2),y=12+50.F*(i/2);word.quad={x,y,x+120,y,x+120,y+32,x,y+32};word.confidence=.99F;word.ink_fitted=true;word.has_colors=true;word.colors={Qt::black,QColor(0,230,180)};overlay->page.words.push_back(std::move(word)); }
            overlay->reading_target=solid;if(!overlay->prepare())return 1;if(hidden)overlay->setAttribute(Qt::WA_DontShowOnScreen);
            if(!overlay->position_native())return 1;overlay->show();if(!overlay->position_native())return 1;const auto ow=reinterpret_cast<HWND>(overlay->winId());
            const auto pid=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()));
            if(!SetPropW(sw,L"OkuReadPrototype.PointSource",pid) || !SetPropW(ow,L"OkuReadPrototype.PointOverlay",pid) || !SetWindowDisplayAffinity(ow,WDA_NONE))return 1;
            SetPropW(ow,L"OkuReadPrototype.ExpectedDocuments",reinterpret_cast<HANDLE>(INT_PTR(3)));SetPropW(ow,L"OkuReadPrototype.ProbeX",reinterpret_cast<HANDLE>(INT_PTR(rectangle.left+24)));SetPropW(ow,L"OkuReadPrototype.ProbeY",reinterpret_cast<HANDLE>(INT_PTR(rectangle.top+26)));
            sources.push_back(std::move(source));overlays.push_back(std::move(overlay));continue;
        }
        auto flags=Qt::Tool|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|Qt::WindowDoesNotAcceptFocus;if(!solid)flags|=Qt::WindowTransparentForInput;
        auto overlay=std::make_unique<QTextEdit>(nullptr);overlay->setWindowFlags(flags);overlay->setReadOnly(true);overlay->setUndoRedoEnabled(false);overlay->setAcceptRichText(false);overlay->setFrameStyle(QFrame::NoFrame);
        overlay->setAccessibleName(QStringLiteral("Generated spatial overlay text"));overlay->setAccessibleIdentifier(QStringLiteral("generatedOverlayText"));overlay->setPlainText(QStringLiteral("Overlay generated words"));
        auto font=overlay->font();font.setPointSize(18);overlay->setFont(font);overlay->setAttribute(Qt::WA_ShowWithoutActivating);overlay->setAttribute(Qt::WA_TranslucentBackground);overlay->setAttribute(Qt::WA_TransparentForMouseEvents,!solid);
        // An opaque text plate models the product's word backgrounds, avoiding
        // a hit-test result that depends on a hole inside an individual glyph.
        overlay->setStyleSheet(QStringLiteral("QTextEdit { background: white; color: black; }"));overlay->setGeometry(QRect(source->pos()+QPoint(12,12),QSize(std::max(40,source->width()-24),60)));
        if(hidden)overlay->setAttribute(Qt::WA_DontShowOnScreen);
        source->show();overlay->show();const auto pid=reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()));
        const auto sw=reinterpret_cast<HWND>(source->winId()),ow=reinterpret_cast<HWND>(overlay->winId());
        if(!SetPropW(sw,L"OkuReadPrototype.PointSource",pid) || !SetPropW(ow,L"OkuReadPrototype.PointOverlay",pid))return 1;
        sources.push_back(std::move(source));overlays.push_back(std::move(overlay));
    }
    QProcess helper,source_child;QByteArray source_notifications,helper_report;const auto command=load?QStringLiteral("--overlay-load-probe"):revoke?QStringLiteral("--overlay-revoke-probe"):QStringLiteral("--overlay-point-probe");
    helper.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));helper.setArguments({command,QString::number(QCoreApplication::applicationPid())});
    helper.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });int result=124;
    for(auto* child:{&helper,&source_child})QObject::connect(child,&QProcess::started,&app,[&,child] {
        const auto process=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(child->processId()));
        const bool assigned=process && AssignProcessToJobObject(job,process);if(process)CloseHandle(process);if(!assigned)app.quit();
    });
    QObject::connect(&helper,&QProcess::readyReadStandardOutput,&app,[&] {
        helper_report+=helper.readAllStandardOutput();if(revoke && helper_report.contains("overlay_range_held")) { revoke=false;overlays.clear();helper.write("C",1); }
    });
    QObject::connect(&helper,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&app,[&](int code,QProcess::ExitStatus) { helper_report+=helper.readAllStandardOutput();std::cout.write(helper_report.constData(),helper_report.size());result=code;app.quit(); });
    if(cross) {
        source_child.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_source_test.exe"));source_child.setArguments({hidden?QStringLiteral("--hidden-provider-protocol"):QStringLiteral("--desktop-reserved")});
        source_child.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) { a->flags|=CREATE_NO_WINDOW; });
        QObject::connect(&source_child,&QProcess::readyReadStandardOutput,&app,[&] {
            source_notifications+=source_child.readAllStandardOutput();if(!source_notifications.contains("READY\n"))return;source_notifications.clear();
            for(auto& overlay:overlays) { overlay->raise();if(auto* canvas=dynamic_cast<okuread::prototype::Canvas*>(overlay.get())) { if(!canvas->position_native() || !SetWindowDisplayAffinity(reinterpret_cast<HWND>(canvas->winId()),WDA_NONE)) { app.quit();return; } } }
            helper.setArguments({command,QString::number(QCoreApplication::applicationPid()),QString::number(source_child.processId())});QTimer::singleShot(100,&app,[&] { helper.start(); });
        });source_child.start();
    } else QTimer::singleShot(250,&app,[&] { helper.start(); });
    QTimer::singleShot(8000,&app,&QCoreApplication::quit);app.exec();
    if(helper.state()!=QProcess::NotRunning) { helper.kill();helper.waitForFinished(1000); }
    if(source_child.state()!=QProcess::NotRunning) { source_child.write("Q",1);source_child.closeWriteChannel();if(!source_child.waitForFinished(1000)) { source_child.kill();source_child.waitForFinished(1000); } }
    CloseHandle(job);return result;
}
