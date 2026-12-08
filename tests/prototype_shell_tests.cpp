#include "shell.hpp"
#include "isolated_desktop.hpp"
#include "desktop_session.hpp"
#include "reading_view.hpp"
#include <windows.h>
#include <richedit.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QDir>
#include <QFontDatabase>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScreen>
#include <QTimer>
#include <iostream>
#include <string_view>

namespace {
void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
bool until(const std::function<bool()>& condition,int timeout) {
    QElapsedTimer timer;timer.start();
    while(!condition() && timer.elapsed()<timeout) { QEventLoop loop;QTimer::singleShot(10,&loop,&QEventLoop::quit);loop.exec(); }
    return condition();
}
}
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    const bool native_hidden=argc==2 && std::string_view(argv[1])=="--hidden-uia";
    qputenv("QT_QPA_PLATFORM",native_hidden?"windows":"offscreen");QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    try {
        using namespace okuread::prototype;
        DWORD session_id{};require(ProcessIdToSessionId(GetCurrentProcessId(),&session_id)!=FALSE,"Cannot identify the local Windows session for the generated test.");
        if(native_hidden) {
            ReadingView literal({});const auto literal_host=reinterpret_cast<HWND>(literal.handle());
            const auto literal_child=GetDlgItem(literal_host,1001);const auto sample=QStringLiteral("{\\rtf1 literal OCR} — ş Ğ 😀\nSecond generated line");literal.set_document(sample);
            std::array<wchar_t,256> buffer{};GETTEXTEX get{sizeof(buffer),GT_DEFAULT,1200,nullptr,nullptr};
            const auto count=SendMessageW(literal_child,EM_GETTEXTEX,reinterpret_cast<WPARAM>(&get),reinterpret_cast<LPARAM>(buffer.data()));
            const auto actual=QString::fromWCharArray(buffer.data(),static_cast<int>(count)).replace(QStringLiteral("\r\n"),QStringLiteral("\n")).replace(QChar('\r'),QChar('\n'));
            require(!IsWindowVisible(literal_host) && actual.trimmed()==sample.trimmed() && literal.contract(),"The hidden native document interpreted OCR as markup, lost Unicode or exposed its window.");
            literal.set_document({});GETTEXTLENGTHEX measure{GTL_DEFAULT,1200};
            require(SendMessageW(literal_child,EM_GETTEXTLENGTHEX,reinterpret_cast<WPARAM>(&measure),0)==0,"Clearing the native document retained accessible text.");
            okuread::prototype::Shell shell(true);shell.refresh();require(until([&] { return shell.has_snapshot(); },5000),"Hidden reading host did not receive generated text.");
            require(!shell.screenshots_allowed() && shell.qualification_capture_policy(),"Screenshots were allowed at startup or an own window lacked capture exclusion.");
            require(shell.allow_screenshots(true) && shell.qualification_capture_policy(),"Screenshot mode did not remove capture exclusion from every own window/canvas.");
            shell.refresh();require(shell.screenshots_allowed() && shell.qualification_capture_policy() && !shell.allow_screenshots(false),"Refresh did not restore exclusion before requesting OCR, or permitted an unsafe mid-capture setting change.");
            require(until([&] { return shell.has_snapshot(); },5000) && shell.qualification_capture_policy(),"Completed OCR did not restore the selected screenshot mode.");
            require(shell.allow_screenshots(false) && shell.qualification_capture_policy(),"Disabling screenshot mode did not re-establish exclusion.");
            require(shell.document().contains(QStringLiteral("Dialogue")),"Native reading host discarded confident text with refused visual placement.");
            const auto address=shell.qualification_reading_window(true);require(address && !IsWindowVisible(reinterpret_cast<HWND>(address)),"Hidden-provider fixture unexpectedly showed its reading window.");
            const auto host=reinterpret_cast<HWND>(address);const bool registered=WTSRegisterSessionNotification(host,NOTIFY_FOR_THIS_SESSION)!=FALSE;
            const bool available=desktop_session_available(session_id);const bool unregistered=!registered || WTSUnRegisterSessionNotification(host)!=FALSE;
            require(registered && unregistered,"The hidden native host could not register and release local-session notifications.");
            std::cout << "{\"event\":\"prototype_session_notifications\",\"registered_and_released\":true,\"local_desktop_available\":" << (available?"true":"false") << ",\"desktop_used\":false}\n";
            QProcess helper;helper.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_accessibility_probe.exe"));helper.setArguments({QStringLiteral("--reading-probe"),QString::number(address),QString::number(QCoreApplication::applicationPid())});
            helper.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags|=CREATE_NO_WINDOW; });helper.start();
            require(until([&] { return helper.state()==QProcess::NotRunning; },3000),"Hidden reading host's MTA client timed out.");
            const auto report=helper.readAllStandardOutput();std::cout << report.constData();
            const auto reading=QJsonDocument::fromJson(report).object();
            require(helper.exitCode()==0 && reading.value("passed").toBool() && reading.value("text_characters").toInt(-1)==shell.document().trimmed().size() && reading.value("legacy_text").toBool() && reading.value("value_text").toBool(),"The native reading provider did not expose the complete generated snapshot through UIA Text/Value and MSAA while hidden.");
            require(!IsWindowVisible(reinterpret_cast<HWND>(address)),"The provider test host became visible.");
            QProcess source;source.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_source_test.exe"));source.setArguments({QStringLiteral("--hidden-provider-protocol")});
            source.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags|=CREATE_NO_WINDOW; });QByteArray events;
            QObject::connect(&source,&QProcess::readyReadStandardOutput,&app,[&] { events+=source.readAllStandardOutput(); });source.start();
            require(until([&] { return events.contains("READY\n"); },2000),"Hidden source provider did not become ready.");
            helper.setArguments({QStringLiteral("--source-probe"),QString::number(source.processId()),QString::number(QGuiApplication::screens().size())});helper.start();
            require(until([&] { return helper.state()==QProcess::NotRunning; },3000),"The source labels' MTA client timed out.");
            const auto labels=helper.readAllStandardOutput();std::cout << labels.constData();const auto object=QJsonDocument::fromJson(labels).object();
            require(helper.exitCode()==0 && object.value("passed").toBool() && object.value("visible_windows").toInt(-1)==0,"Native source labels were inaccessible or their test windows became visible.");
            source.write("Q",1);source.closeWriteChannel();require(until([&] { return source.state()==QProcess::NotRunning; },2000) && source.exitCode()==0,"Hidden source test did not close.");
            shell.close_overlay();helper.setArguments({QStringLiteral("--empty-reading-probe"),QString::number(address),QString::number(QCoreApplication::applicationPid())});helper.start();
            require(until([&] { return helper.state()==QProcess::NotRunning; },3000),"The native accessibility clear check timed out.");
            const auto cleared=helper.readAllStandardOutput();std::cout << cleared.constData();const auto empty=QJsonDocument::fromJson(cleared).object();
            require(helper.exitCode()==0 && empty.value("passed").toBool() && empty.value("text_characters").toInt(-1)==0,"Close left recognized text available through a native accessibility interface.");
            return 0;
        }
        QProcess source;source.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_source_test.exe"));source.setArguments({QStringLiteral("--offscreen-protocol")});
        source.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags|=CREATE_NO_WINDOW; });
        QByteArray source_events;QObject::connect(&source,&QProcess::readyReadStandardOutput,&app,[&] { source_events+=source.readAllStandardOutput(); });source.start();
        require(until([&] { return source_events.contains("READY\n"); },2000),"The generated source's actual child-process ready pipe did not work offscreen.");
        source.write("B",1);require(until([&] { return source_events.contains("BETA\n"); },2000),"The generated source's actual child-process update pipe did not work offscreen.");
        source.write("Q",1);source.closeWriteChannel();require(until([&] { return source.state()==QProcess::NotRunning; },2000) && source.exitCode()==0,"The generated source's Close pipe did not end its offscreen process.");
        using okuread::prototype::Shell;Shell shell(true);require(shell.accessible_contract(),"Native widgets do not expose the required accessible text/action interfaces.");
        require(!shell.worker_running() && !shell.has_snapshot(),"Startup scheduled worker work.");
        MSG deactivated{};deactivated.message=WM_ACTIVATEAPP;deactivated.wParam=FALSE;qintptr ignored{};
        shell.refresh();shell.nativeEventFilter({},&deactivated,&ignored);require(until([&] { return shell.has_snapshot(); },5000),"A focus change prevented the requested generated snapshot.");
        require(shell.document().contains(QStringLiteral("Generated")) && shell.document().contains(QStringLiteral("Dialogue")) && shell.document().contains(QStringLiteral("12345")) && !shell.document().contains(QStringLiteral("Uncertain")),"Reading view lost confident dialogue/numbers or included an uncertain reading by default.");
        const auto retained=shell.document();shell.nativeEventFilter({},&deactivated,&ignored);
        require(shell.has_snapshot() && shell.document()==retained,"Ordinary foreground changes erased the screen-reader snapshot.");
        MSG session_event{};session_event.message=WM_WTSSESSION_CHANGE;session_event.wParam=WTS_SESSION_LOCK;session_event.lParam=static_cast<LPARAM>(session_id+1);
        shell.nativeEventFilter({},&session_event,&ignored);require(shell.document()==retained,"Another Windows session invalidated this session's snapshot.");
        session_event.lParam=static_cast<LPARAM>(session_id);shell.nativeEventFilter({},&session_event,&ignored);
        require(!shell.has_snapshot() && shell.document().isEmpty() && !shell.qualification_session_open(),"Windows lock retained published text or result authority.");
        shell.refresh();require(!shell.qualification_session_open() && !shell.has_snapshot() && shell.status().contains(QStringLiteral("locked")),"Refresh started while the Windows session was unavailable.");
        session_event.wParam=WTS_SESSION_UNLOCK;shell.nativeEventFilter({},&session_event,&ignored);
        require(!shell.qualification_session_open() && !shell.has_snapshot(),"Unlock automatically restarted OCR or restored a stale document.");
        shell.refresh();require(until([&] { return shell.has_snapshot(); },5000),"An explicit Refresh after unlock could not create a new snapshot.");
        shell.refresh();session_event.wParam=WTS_REMOTE_DISCONNECT;shell.nativeEventFilter({},&session_event,&ignored);
        require(!shell.has_snapshot() && shell.document().isEmpty() && !shell.qualification_session_open(),"Disconnect retained an active snapshot session.");
        require(until([&] { return shell.status().contains(QStringLiteral("cancelled"),Qt::CaseInsensitive); },2000),"The disconnected request did not drain.");
        require(!shell.has_snapshot() && shell.document().isEmpty(),"A late reply restored text after disconnect.");
        session_event.wParam=WTS_REMOTE_CONNECT;shell.nativeEventFilter({},&session_event,&ignored);
        require(!shell.qualification_session_open(),"Reconnect automatically restarted OCR.");
        shell.refresh();require(until([&] { return shell.has_snapshot(); },5000),"Explicit Refresh after reconnect failed.");
        require(shell.fixture_render(QDir::currentPath(),12) && shell.fixture_render(QDir::currentPath(),48) && shell.fixture_render(QDir::currentPath(),72),"Large-text surfaces escaped the work area or could not be rendered offscreen.");
        require(shell.accessible_contract(),"Large text broke accessible controls.");
        shell.refresh();shell.refresh();shell.refresh();
        require(until([&] { return shell.has_snapshot(); },5000),"Replaceable Refresh failed to publish the latest request.");
        shell.refresh();shell.close_overlay();require(!shell.has_snapshot() && shell.document().isEmpty(),"Close did not revoke visible/accessibility text immediately.");
        require(until([&] { return shell.status().contains(QStringLiteral("cancelled"),Qt::CaseInsensitive); },2000),"Cancelled request did not drain.");
        require(!shell.has_snapshot() && shell.document().isEmpty(),"A late reply resurrected a closed snapshot.");
        shell.refresh();require(until([&] { return shell.has_snapshot(); },5000),"Reopen after cancellation failed.");
        shell.close_overlay();shell.fixture_worker_stalls(true);require(until([&] { return !shell.worker_running(); },2000),"Fixture worker did not stop.");
        shell.refresh();require(until([&] { return shell.status().contains(QStringLiteral("entered the stall fixture")); },3000),"Stalled worker fixture did not begin its blocked call.");
        unsigned ticks{};QTimer heartbeat;heartbeat.setInterval(10);QObject::connect(&heartbeat,&QTimer::timeout,&app,[&] { ++ticks; });heartbeat.start();
        QElapsedTimer close;close.start();session_event.wParam=WTS_SESSION_LOCK;shell.nativeEventFilter({},&session_event,&ignored);shell.close_overlay();require(close.elapsed()<100 && !shell.has_snapshot(),"Lock or Close blocked on the stalled child.");
        require(until([&] { return !shell.worker_running(); },5000),"The stalled child survived the cancellation deadline.");
        heartbeat.stop();require(ticks>100,"The UI event loop froze while the worker was stalled.");
        session_event.wParam=WTS_SESSION_UNLOCK;shell.nativeEventFilter({},&session_event,&ignored);
        shell.fixture_worker_stalls(false);shell.refresh();require(until([&] { return shell.has_snapshot(); },5000),"A clean child could not recover after a stalled one.");
        shell.close_overlay();
        std::cout << "{\"event\":\"prototype_shell_offscreen\",\"passed\":true,\"late_reply_rejected\":true,\"stalled_worker_recovered\":true,\"session_lock_disconnect_revoked\":true,\"explicit_resume_only\":true,\"desktop_used\":false,\"input\":\"generated_metadata_only\"}\n";
        return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
