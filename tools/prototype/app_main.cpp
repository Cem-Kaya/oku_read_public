#include "shell.hpp"
#include "isolated_desktop.hpp"
#include "reading_hold.hpp"
#include <windows.h>
#include <QApplication>
#include <QMessageBox>
#include <QWinEventNotifier>
#include <QElapsedTimer>
#include <QTimer>
#include <QScopedValueRollback>
#include <string>
#include <string_view>

int main(int argc,char** argv) {
    bool check=false,hidden=false,reserved=false,isolated=false;
    for(int i=1;i<argc;++i) { const std::string_view argument(argv[i]);check=check || argument=="--reading-check";hidden=hidden || argument=="--hidden-lifecycle-check";reserved=reserved || argument=="--desktop-reserved";isolated=isolated || argument=="--isolated-desktop-test"; }
    if(check && !reserved)return 77;if(hidden && check)return 77;
    if(hidden && !okuread::prototype::on_isolated_test_desktop())return 77;
    // Background GUI tests: refuse anything except a verified private desktop.
    if(isolated && (check || hidden || reserved || !okuread::prototype::on_isolated_test_desktop()))return 77;
    if(hidden)qputenv("QT_QPA_PLATFORM","windows");
    QApplication app(argc,argv);QCoreApplication::setOrganizationName(QStringLiteral("OkuRead"));QCoreApplication::setApplicationName(QStringLiteral("OkuReadPrototype"));
    app.setQuitOnLastWindowClosed(false);
    // A second launch wakes the existing controls, without broadcast messages,
    // input synthesis, another capture worker or a second global hotkey owner.
    // An isolated test instance is scoped to its private desktop and can never
    // wake, or be woken by, the owner's application.
    const std::wstring instance_name=isolated?L"Local\\OkuReadPrototypeIsolated-v1-"+okuread::prototype::thread_desktop_name():hidden?L"Local\\OkuReadPrototypeQualification-v1-"+okuread::prototype::thread_desktop_name():L"Local\\OkuReadPrototypeControls-v1";
    const auto instance=CreateEventW(nullptr,FALSE,FALSE,instance_name.c_str());
    if(!instance)return 2;
    if(GetLastError()==ERROR_ALREADY_EXISTS) { SetEvent(instance);CloseHandle(instance);return 0; }
    int result{};
    try {
        okuread::prototype::Shell shell(hidden,isolated);QWinEventNotifier wake(instance);
        if(QCoreApplication::arguments().contains(QStringLiteral("--diagnostics")))shell.qualification_diagnostics();
        if(QCoreApplication::arguments().contains(QStringLiteral("--allow-screenshots")))shell.allow_screenshots(true);
        QObject::connect(&wake,&QWinEventNotifier::activated,&shell,[&] { shell.show_controls(); });
        QTimer poll;QElapsedTimer elapsed;okuread::prototype::ReadingHold held;int stage{};bool finishing=false,polling=false;HWND reading_window{};
        const auto finish=[&](int code) { if(finishing)return;finishing=true;poll.stop();result=code;shell.quit(); };
        if(check || hidden) {
            result=1;
            shell.qualification_diagnostics();if(check) { shell.allow_screenshots(true);shell.enable_on_screen_reading(true); }
            poll.setInterval(50);elapsed.start();
            QObject::connect(&poll,&QTimer::timeout,&shell,[&] {
                if(finishing || polling)return;QScopedValueRollback guard(polling,true);
                if(elapsed.elapsed()>=90000 || shell.qualification_request_failed()) { finish(1);return; }
                if(stage==0) { stage=1;shell.refresh();return; }
                if(stage==1 && shell.has_snapshot()) {
                    reading_window=reinterpret_cast<HWND>(shell.qualification_reading_window(hidden));if(!reading_window) { finish(1);return; }
                    const auto* snapshot=shell.qualification_snapshot();if(!snapshot) { finish(1);return; }
                    SetPropW(reading_window,L"OkuReadPrototype.CheckState",reinterpret_cast<HANDLE>(UINT_PTR(2)));held.observe(snapshot->token,elapsed.elapsed());stage=2;return;
                }
                if(stage==2)if(const auto* snapshot=shell.qualification_snapshot())held.observe(snapshot->token,elapsed.elapsed());
                if(stage==2 && (!shell.qualification_session_open() || held.elapsed(elapsed.elapsed(),hidden?250:60000))) {
                    if(IsWindow(reading_window))SetPropW(reading_window,L"OkuReadPrototype.CheckState",reinterpret_cast<HANDLE>(UINT_PTR(3)));finish(0);
                }
            });poll.start();
        }
        if(!hidden)shell.show_controls();const auto event_result=app.exec();if(!check && !hidden)result=event_result;
    } catch(const std::exception&) {
        if(!hidden && !isolated)QMessageBox::critical(nullptr,QStringLiteral("OkuRead could not start"),QStringLiteral("OkuRead could not initialize its local reading controls. No screen capture was started. Close OkuRead and check the prototype files before trying again."));result=2;
    }
    CloseHandle(instance);return result;
}
