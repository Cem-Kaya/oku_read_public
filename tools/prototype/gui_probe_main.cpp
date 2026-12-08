#include "shell.hpp"
#include "isolated_desktop.hpp"
#include <windows.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScreen>
#include <QTimer>
#include <iostream>

namespace {
using namespace okuread::prototype;
QString key(QString value) { return value.toLower().remove(' '); }
struct Summary { unsigned alpha{},beta{},hit_monitors{},word_monitors{},readable_words{};bool source_only{true}; };
Summary summarize(const Snapshot& snapshot,DWORD source_pid,bool headless) {
    Summary summary;
    for(const auto& page:snapshot.pages) {
        bool hits=false,readable=false;
        for(const auto& word:page.words) {
            const auto text=key(word.text);summary.alpha+=text==QStringLiteral("alpha");summary.beta+=text==QStringLiteral("beta");
            if(text==QStringLiteral("refresh") || text==QStringLiteral("snapshot") || text==QStringLiteral("options") || text==QStringLiteral("models"))summary.source_only=false;
            if(word.can_read())++summary.readable_words;
            if(!word.can_draw())continue;readable=true;if(headless)continue;const auto center=word.bounds().center();DWORD pid{};
            const auto window=WindowFromPoint({page.desktop.x+static_cast<LONG>(center.x()),page.desktop.y+static_cast<LONG>(center.y())});
            GetWindowThreadProcessId(window,&pid);if(source_pid?pid==source_pid:pid && pid!=GetCurrentProcessId())hits=true;
        }
        summary.hit_monitors+=hits;summary.word_monitors+=readable;
    }
    return summary;
}
void report(QJsonObject object) { std::cout << QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString() << '\n' << std::flush; }
}
int main(int argc,char** argv) {
    const bool hidden_reading=argc==2 && std::string_view(argv[1])=="--hidden-reading-trial";
    const bool headless=hidden_reading || (argc==2 && std::string_view(argv[1])=="--hidden-harness");
    if(headless && !okuread::prototype::on_isolated_test_desktop())return 77;
    const bool reading_trial=hidden_reading || (argc==3 && std::string_view(argv[1])=="--desktop-reserved" && std::string_view(argv[2])=="--reading-trial");
    const bool existing=headless || reading_trial || (argc==3 && std::string_view(argv[1])=="--desktop-reserved" && std::string_view(argv[2])=="--existing-source");
    if(!headless && !existing && (argc!=2 || std::string_view(argv[1])!="--desktop-reserved"))return 77;
    if(headless)qputenv("QT_QPA_PLATFORM","windows");
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);QCoreApplication::setOrganizationName(QStringLiteral("OkuRead"));QCoreApplication::setApplicationName(QStringLiteral("OkuReadPrototype"));
    Shell shell(headless);QProcess source,uia;QTimer poll,deadline,hold_timer;int stage{},exit_code=1;bool finished=false;
    report({{"event","prototype_font_initialization"},{"elapsed_ms",shell.qualification_font_preparation_ms()},{"before_controls_visible",true}});
    if(reading_trial && !shell.allow_screenshots(true))return 1;
    HWND reading_window{};okuread::RequestToken reading_token{};QElapsedTimer reading_hold;
    HANDLE job=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) { if(job)CloseHandle(job);return 1; }
    const auto done=[&](bool passed,const QString& reason) {
        if(finished)return;finished=true;poll.stop();deadline.stop();hold_timer.stop();exit_code=passed?0:1;
        report({{"event","prototype_desktop_result"},{"passed",passed},{"reason",reason},{"stage",stage},{"reading_trial",reading_trial},{"screenshots_allowed",shell.screenshots_allowed()},{"worker_running",shell.worker_running()},{"status",shell.status()},{"desktop_used",!headless},{"generated_source",!existing},{"images_saved",false},{"recognized_text_saved",false},{"input_sent",false},{"settings_changed",false}});
        shell.close_overlay();if(source.state()!=QProcess::NotRunning) { source.write("Q",1);source.closeWriteChannel(); }if(uia.state()!=QProcess::NotRunning)uia.kill();QTimer::singleShot(100,&app,&QCoreApplication::quit);
    };
    hold_timer.setSingleShot(true);hold_timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&hold_timer,&QTimer::timeout,&app,[&] {
        if(finished)return;const auto held_ms=reading_hold.elapsed();
        // Timer delivery and integer conversion can precede the monotonic
        // deadline by a fraction of a millisecond. Re-arm instead of closing
        // early or weakening the promised minimum hold.
        if(held_ms<60000) { hold_timer.start(static_cast<int>(60000-held_ms));return; }
        report({{"event","prototype_reading_hold_completed"},{"elapsed_ms",held_ms},{"automatic_refresh",false}});shell.close_overlay();
        done(!shell.has_snapshot() && shell.document().isEmpty(),QStringLiteral("One snapshot remained unchanged for the reading hold, then the test closed it. Assistive-technology reading still requires owner feedback."));
    });
    const auto attach=[&](QProcess& child) {
        const auto handle=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(child.processId()));
        const auto okay=handle && AssignProcessToJobObject(job,handle);if(handle)CloseHandle(handle);if(!okay)done(false,QStringLiteral("Test-child lifetime could not be secured."));
    };
    source.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_source_test.exe"));source.setArguments({QStringLiteral("--desktop-reserved")});
    for(auto* child:{&source,&uia}) {
        child->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags|=CREATE_NO_WINDOW; });
        QObject::connect(child,&QProcess::started,&app,[&,child] { attach(*child); });
        QObject::connect(child,&QProcess::readyReadStandardError,&app,[child] { child->readAllStandardError(); });
        QObject::connect(child,&QProcess::errorOccurred,&app,[&](QProcess::ProcessError error) { if(error==QProcess::FailedToStart)done(false,QStringLiteral("A prepared test child could not start.")); });
    }
    QByteArray notifications;
    QObject::connect(&source,&QProcess::readyReadStandardOutput,&app,[&] {
        notifications+=source.readAllStandardOutput();if(notifications.size()>4096) { done(false,QStringLiteral("Unexpected source-test output."));return; }
        while(notifications.contains('\n')) {
            const auto line=notifications.first(notifications.indexOf('\n'));notifications.remove(0,line.size()+1);
            report({{"event","prototype_source_receipt"},{"ready",line=="READY"},{"updated",line=="BETA"},{"compositor_failed",line=="COMPOSITOR_FAILED"}});
            if(line=="COMPOSITOR_FAILED") { done(false,QStringLiteral("The generated source compositor receipt failed."));return; }
            if(line=="READY" && stage==0) {
                uia.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));
                uia.setArguments({QStringLiteral("--source-probe"),QString::number(source.processId()),QString::number(QGuiApplication::screens().size())});uia.start();
                QTimer::singleShot(3000,&app,[&] { if(!finished && stage==0)done(false,QStringLiteral("Generated source accessibility validation timed out.")); });
            }
            else if(line=="BETA" && stage==3) { stage=4;shell.refresh(); }
        }
    });
    QObject::connect(&source,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&app,[&] { if(!finished)done(false,QStringLiteral("Generated source test closed. No further screen test was started.")); });
    QObject::connect(&uia,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&app,[&](int code,QProcess::ExitStatus) {
        if(finished)return;const auto bytes=uia.readAllStandardOutput();const auto object=QJsonDocument::fromJson(bytes).object();
        report(object);if(code || !object.value("passed").toBool()) { done(false,stage==0?QStringLiteral("The generated source labels did not pass their MTA UIA check."):QStringLiteral("The real reading view did not pass its MTA UIA text check."));return; }
        if(stage==0) { stage=1;shell.refresh();return; }
        if(object.value("text_characters").toInt(-1)!=shell.document().trimmed().size()) { done(false,QStringLiteral("The reading provider did not expose the complete snapshot."));return; }
        if(reading_trial) {
            const auto* snapshot=shell.qualification_snapshot();if(!snapshot) { done(false,QStringLiteral("The reading snapshot was lost before its hold."));return; }
            reading_token=snapshot->token;stage=5;const int hold_ms=60000;reading_hold.start();
            report({{"event","prototype_reading_available"},{"hold_ms",hold_ms},{"automatic_refresh",false},{"reading_trial",true},{"desktop_text_saved",false}});
            deadline.start(hold_ms+5000);
            hold_timer.start(hold_ms);return;
        }
        if(existing) { stage=4;shell.refresh();return; }
        stage=3;source.write("B",1);
    });
    QString last_status;poll.setInterval(30);QObject::connect(&poll,&QTimer::timeout,&app,[&] {
        if(finished)return;
        if(last_status!=shell.status()) { last_status=shell.status();report({{"event","prototype_status"},{"stage",stage},{"status",last_status}}); }
        if(stage>=1 && !shell.qualification_session_open()) {
            if(stage==5 && !shell.has_snapshot() && shell.document().isEmpty())done(true,QStringLiteral("The owner closed the retained snapshot."));
            else done(false,QStringLiteral("Overlay closed; the test was cancelled."));return;
        }
        if(stage==5) {
            const auto* snapshot=shell.qualification_snapshot();
            if(!snapshot || snapshot->token!=reading_token) { done(false,QStringLiteral("The held reading snapshot changed unexpectedly."));return; }
            if(!headless && !IsWindowVisible(reading_window)) {
                report({{"event","prototype_reading_visibility_lost"},{"held_ms",reading_hold.elapsed()},{"is_window",IsWindow(reading_window)!=FALSE},{"minimized",IsIconic(reading_window)!=FALSE},
                    {"show_state",static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(reading_window,L"OkuReadPrototype.ShowState")))-1},
                    {"show_reason",static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(reading_window,L"OkuReadPrototype.ShowReason")))-1},
                    {"has_owner",GetWindow(reading_window,GW_OWNER)!=nullptr},{"explicit_close",shell.qualification_reading_closed()}});
                done(shell.qualification_reading_closed(),shell.qualification_reading_closed()?QStringLiteral("The owner closed the reading view."):QStringLiteral("The reading view became hidden unexpectedly."));return;
            }
            if(!headless && !(GetWindowLongPtrW(reading_window,GWL_EXSTYLE)&WS_EX_TOPMOST)) { done(false,QStringLiteral("The reading view lost its topmost style."));return; }
            return;
        }
        if((stage==1 || stage==4) && shell.qualification_request_failed()) { done(false,QStringLiteral("OCR stopped without a snapshot: ")+shell.status());return; }
        if(stage!=1 && stage!=4)return;const auto* snapshot=shell.qualification_snapshot();if(!snapshot)return;
        const auto summary=summarize(*snapshot,static_cast<DWORD>(source.processId()),headless);const auto expected=static_cast<unsigned>(snapshot->pages.size())*5;
        for(const auto& layout:shell.qualification_layout())report({{"event","prototype_layout"},{"complete",layout.complete},{"preparation_ms",layout.preparation_ms},
            {"shaping_ms",layout.stage_ms[0]},{"line_ms",layout.stage_ms[1]},{"overlap_ms",layout.stage_ms[2]},{"projection_ms",layout.stage_ms[3]},
            {"shaped_words",static_cast<int>(layout.shaped_words)},{"shape_cache_hits",static_cast<int>(layout.shape_cache_hits)},
            {"drawable_words",static_cast<int>(layout.drawable_words)},{"accessible_characters",static_cast<int>(layout.accessible_characters)},{"accessibility_ms",layout.accessibility_ms},{"document_children",static_cast<int>(layout.documents)},{"cluster_preparation_ms",layout.cluster_preparation_ms}});
        const bool words=existing?summary.readable_words>0:(stage==1?summary.alpha==expected && !summary.beta:summary.beta==expected && !summary.alpha);
        const bool recipe=headless?shell.accessible_contract():shell.qualification_window_recipe();
        const bool hits=headless || summary.hit_monitors==(existing?summary.word_monitors:snapshot->pages.size());
        report({{"event","prototype_desktop_snapshot"},{"generation",stage==1?1:2},{"monitors",static_cast<int>(snapshot->pages.size())},
            {"expected_source_markers",static_cast<int>(expected)},{"alpha_markers",static_cast<int>(summary.alpha)},{"beta_markers",static_cast<int>(summary.beta)},
            {"source_markers_checked",!existing},{"source_only",!existing && summary.source_only},{"readable_words",static_cast<int>(summary.readable_words)},
            {"native_recipe",!headless && recipe},{"hit_test_monitors",static_cast<int>(summary.hit_monitors)},
            {"elapsed_ms",snapshot->elapsed_ms},{"gpu_copy_bytes",static_cast<double>(snapshot->copy_bytes)},{"gpu_copy_ms",snapshot->gpu_copy_ms},{"copy_receipt_ms",snapshot->copy_receipt_ms},
            {"gpu_timestamps",snapshot->copy_timestamps},{"cpu_image_bytes",0}});
        if(!words || !recipe || !hits || (!existing && !summary.source_only)) { done(false,QStringLiteral("Readable text, source markers, or native window checks failed."));return; }
        if(stage==4) {
            shell.close_overlay();if(shell.has_snapshot() || !shell.document().isEmpty()) { done(false,QStringLiteral("Close retained text."));return; }
            done(true,headless?QStringLiteral("Generated hidden fixture passed the two-snapshot harness, native MTA reading and Close flow; no desktop capture was used."):
                existing?QStringLiteral("Two actual-desktop snapshots, native window recipe, MTA reading text and immediate Close passed. Known-source exclusion, Narrator/NVDA and physical input acceptance remain separate."):
                QStringLiteral("Both source generations, native window recipe, MTA reading text and immediate Close passed. Narrator/NVDA and physical input acceptance remain separate."));return;
        }
        stage=2;const auto window=shell.qualification_reading_window(headless);if(!window) { done(false,QStringLiteral("Reading host identity was unavailable."));return; }
        reading_window=reinterpret_cast<HWND>(window);
        if(headless && IsWindowVisible(reinterpret_cast<HWND>(window))) { done(false,QStringLiteral("The hidden harness became visible."));return; }
        uia.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));
        uia.setArguments({QStringLiteral("--reading-probe"),QString::number(window),QString::number(QCoreApplication::applicationPid())});uia.start();
        QTimer::singleShot(3000,&app,[&] { if(!finished && stage==2)done(false,QStringLiteral("Reading-provider validation timed out.")); });
    });
    deadline.setSingleShot(true);QObject::connect(&deadline,&QTimer::timeout,&app,[&] { done(false,QStringLiteral("The desktop test reached its bounded runtime. No text result was persisted.")); });
    deadline.start(25000);poll.start();if(existing)QTimer::singleShot(200,&app,[&] { if(!finished) { stage=1;shell.refresh(); } });else source.start();app.exec();
    if(source.state()!=QProcess::NotRunning) { source.kill();source.waitForFinished(1000); }if(uia.state()!=QProcess::NotRunning) { uia.kill();uia.waitForFinished(1000); }
    CloseHandle(job);return exit_code;
}
