#include "shell.hpp"
#include "renderer.hpp"
#include "desktop_session.hpp"
#include "reading_view.hpp"
#include "overlay_canvas.hpp"
#include "overlay_clusters.hpp"
#include "process_deadline.hpp"
#include "isolated_desktop.hpp"
#include <windows.h>
#include <dwmapi.h>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSpinBox>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>
#include <functional>
#include <optional>
#include <utility>

namespace okuread::prototype {
namespace {
constexpr int read_hotkey=0x4f01,controls_hotkey=0x4f02,reading_hotkey=0x4f03;
class Controls final:public QWidget {
public:std::function<void()> closing;
protected:void closeEvent(QCloseEvent* event) override { event->ignore();if(closing)closing(); }
};
class Options final:public QDialog {
public:using QDialog::QDialog;
protected:
    // An accepted QWidget close can destroy its HWND. Keep this reusable
    // dialog's identity, capture policy and accessibility tree across X/Esc.
    void closeEvent(QCloseEvent* event) override { event->ignore();hide(); }
    void reject() override { hide(); }
};
bool capture_affinity(HWND window,DWORD wanted=WDA_EXCLUDEFROMCAPTURE) {
    DWORD affinity{};
    return SetWindowDisplayAffinity(window,wanted) && GetWindowDisplayAffinity(window,&affinity) && affinity==wanted;
}
bool capture_affinity(QWidget* widget,DWORD wanted=WDA_EXCLUDEFROMCAPTURE) { return capture_affinity(reinterpret_cast<HWND>(widget->winId()),wanted); }
QString safe_status(const std::string& value) { return QString::fromUtf8(value).left(8192); }
QWidget* scroll_content(QWidget* window) {
    auto* outer=new QVBoxLayout(window);outer->setContentsMargins(0,0,0,0);
    auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setMinimumSize(0,0);scroll->setFocusPolicy(Qt::StrongFocus);
    auto* content=new QWidget;scroll->setWidget(content);outer->addWidget(scroll);return content;
}
void fit_window(QWidget* window,QWidget* content) {
    const auto* screen=window->screen();if(!screen)screen=QGuiApplication::primaryScreen();if(!screen)return;
    const auto frame=QApplication::style()->pixelMetric(QStyle::PM_TitleBarHeight)+2*QApplication::style()->pixelMetric(QStyle::PM_DefaultFrameWidth);
    const auto area=screen->availableGeometry().size()-QSize(0,frame);
    if(content->layout())content->layout()->activate();
    auto wanted=content->sizeHint().expandedTo(content->minimumSizeHint());
    if(auto* outer=qobject_cast<QVBoxLayout*>(window->layout()))for(int i=0;i<outer->count();++i)if(auto* row=outer->itemAt(i)->layout()) {
        wanted.setWidth(std::max(wanted.width(),row->minimumSize().width()));wanted.rheight()+=row->minimumSize().height()+outer->spacing();
    }
    window->resize(wanted.boundedTo(area));
    if(window->isVisible()) {
        const auto work=screen->availableGeometry();auto fitted=window->frameGeometry();
        fitted.moveLeft(std::clamp(fitted.left(),work.left(),std::max(work.left(),work.right()-fitted.width()+1)));
        fitted.moveTop(std::clamp(fitted.top(),work.top(),std::max(work.top(),work.bottom()-fitted.height()+1)));window->move(fitted.topLeft());
    }
}
}
struct Shell::Impl {
    Shell& owner;bool fixture{},isolated{},stall_fixture{},chatty_fixture{},ready{},preparing{},quitting{},stopping{},positioned{},hotkeys_ok{true},exclusion_ok{true};
    bool session_notifications{},desktop_available{true},palette_pending{},exclusions_pending{},reading_closed{},receiving{},reading_failed{},closing{},reading_dirty{},reading_update_queued{};DWORD desktop_session{};
    ProcessDeadline worker_deadline,quit_deadline;ShellDiagnostics measurements;FixtureFaults faults;
    Session session;std::optional<RequestToken> active;RequestToken prepare_token{};std::uint64_t prepare_id{};
    std::optional<RequestToken> draining_prepare;
    std::optional<ipc::Command> outgoing;std::shared_ptr<const Snapshot> snapshot;HWND foreground{};
    std::unique_ptr<Controls> controls;std::unique_ptr<ReadingView> reading;std::unique_ptr<QDialog> options;
    QWidget *controls_content{},*options_content{};
    QBoxLayout *action_row{},*bottom_row{};QFormLayout* options_form{};
    QLabel *status_label{},*snapshot_label{};
    QPushButton *refresh_button{},*read_button{},*prepare_button{},*close_button{};
    QCheckBox *continuous{},*keep{},*screenshots{},*on_screen{};QSpinBox *font_size{},*budget{};
    std::unique_ptr<QSystemTrayIcon> tray;std::unique_ptr<QMenu> menu;
    std::vector<std::unique_ptr<Canvas>> canvases;std::vector<LayoutMeasurement> layout_measurements;QProcess worker;QByteArray incoming;QTimer watchdog,progress_timer;QString pending_progress;
    HANDLE job{};QString captured_at;HWND diagnostic_window{};unsigned diagnostic_phase{};QTimer diagnostic_heartbeat;
    void numeric_state() noexcept {
        if(!diagnostic_window)return;
        SetPropW(diagnostic_window,L"OkuReadPrototype.Phase",reinterpret_cast<HANDLE>(UINT_PTR(diagnostic_phase)));
        SetPropW(diagnostic_window,L"OkuReadPrototype.Worker",reinterpret_cast<HANDLE>(UINT_PTR(worker.processId())));
        SetPropW(diagnostic_window,L"OkuReadPrototype.Snapshot",reinterpret_cast<HANDLE>(UINT_PTR(snapshot?1:0)));
        const auto native=reading->measurement();double accessibility{};for(const auto& layout:layout_measurements)accessibility+=layout.accessibility_ms;
        const auto measured=[&](const wchar_t* name,double milliseconds) { SetPropW(diagnostic_window,name,reinterpret_cast<HANDLE>(UINT_PTR(std::max(0.,milliseconds)*1000.))); };
        measured(L"OkuReadPrototype.StreamUs",native.streaming_ms);measured(L"OkuReadPrototype.VerifyUs",native.verification_ms);measured(L"OkuReadPrototype.FormatUs",native.formatting_ms);measured(L"OkuReadPrototype.PaintUs",native.paint_ms);measured(L"OkuReadPrototype.PublishUs",measurements.publication_ms);measured(L"OkuReadPrototype.CloseHideUs",measurements.close_hide_ms);measured(L"OkuReadPrototype.AccessibilityUs",accessibility);
        SetPropW(diagnostic_window,L"OkuReadPrototype.NativeCharacters",reinterpret_cast<HANDLE>(UINT_PTR(native.native_characters)));
        SetPropW(diagnostic_window,L"OkuReadPrototype.DocumentVerified",reinterpret_cast<HANDLE>(UINT_PTR(native.document_verified?1:0)));
        SetPropW(diagnostic_window,L"OkuReadPrototype.VerificationFailures",reinterpret_cast<HANDLE>(UINT_PTR(native.verification_failures)));
        SetPropW(diagnostic_window,L"OkuReadPrototype.PaintEvents",reinterpret_cast<HANDLE>(UINT_PTR(native.paint_events)));
        const auto number=[&](const wchar_t* name,unsigned value) { SetPropW(diagnostic_window,name,reinterpret_cast<HANDLE>(UINT_PTR(value))); };
        number(L"OkuReadPrototype.ProtocolFailures",measurements.protocol_failures);number(L"OkuReadPrototype.PublicationFailures",measurements.publication_failures);
        number(L"OkuReadPrototype.AcceptedResults",measurements.accepted_results);number(L"OkuReadPrototype.ResultWords",measurements.result_words);number(L"OkuReadPrototype.DrawableWords",measurements.drawable_words);
        number(L"OkuReadPrototype.FailureStage",measurements.last_failure_stage);number(L"OkuReadPrototype.FailureCode",measurements.last_failure_code);
        number(L"OkuReadPrototype.FailureOffset",measurements.last_failure_offset);number(L"OkuReadPrototype.FailureBytes",measurements.last_failure_bytes);
        const auto presentation=presentation_state();number(L"OkuReadPrototype.PlannedWords",presentation.planned_words);number(L"OkuReadPrototype.SpatialWords",presentation.spatial_words);
        number(L"OkuReadPrototype.VisiblePlateCandidates",presentation.visible_plate_candidates);number(L"OkuReadPrototype.OverlayPaintEvents",presentation.paint_events);
        number(L"OkuReadPrototype.MaskedMonitors",snapshot?snapshot->masked_monitors:0);
        number(L"OkuReadPrototype.ClusterWindows",static_cast<unsigned>(canvases.size()));number(L"OkuReadPrototype.ClusterOmittedWords",measurements.cluster_omitted_words);
    }
    struct Phase {
        Impl& self;unsigned previous;Phase(Impl& owner,unsigned value):self(owner),previous(owner.diagnostic_phase) { if(self.diagnostic_window) { self.diagnostic_phase=value;self.numeric_state(); } }
        ~Phase() { if(self.diagnostic_window) { self.diagnostic_phase=previous;self.numeric_state(); } }
    };
    double font_preparation_ms{};
    Canvas::Presentation presentation_state() const noexcept {
        Canvas::Presentation result;result.planned_words=measurements.planned_words;
        for(const auto& canvas:canvases) { const auto value=canvas->presentation();result.spatial_words+=value.spatial_words;result.visible_plate_candidates+=value.visible_plate_candidates;result.paint_events+=value.paint_events; }
        return result;
    }
    Impl(Shell& shell,bool offscreen,bool private_desktop):owner(shell),fixture(offscreen),isolated(private_desktop) {
        if(isolated && (fixture || !on_isolated_test_desktop()))throw std::runtime_error("The isolated GUI test mode requires its private non-input desktop.");
        const bool session_known=ProcessIdToSessionId(GetCurrentProcessId(),&desktop_session)!=FALSE;
        font_preparation_ms=prepare_render_fonts();
        controls=std::make_unique<Controls>();controls->setWindowTitle(QStringLiteral("OkuRead — snapshot controls"));controls->setWindowFlag(Qt::WindowStaysOnTopHint);
        controls->setAttribute(Qt::WA_ShowWithoutActivating);controls->closing=[&] { owner.close_overlay(); };
        controls_content=scroll_content(controls.get());auto* layout=new QVBoxLayout(controls_content);snapshot_label=new QLabel(QStringLiteral("One-shot screen reading"));snapshot_label->setWordWrap(true);layout->addWidget(snapshot_label);
        auto* row=new QHBoxLayout;action_row=row;refresh_button=new QPushButton(QStringLiteral("&Refresh"));read_button=new QPushButton(QStringLiteral("Read &document"));
        row->addWidget(refresh_button);row->addWidget(read_button);static_cast<QVBoxLayout*>(controls->layout())->insertLayout(0,row);
        refresh_button->setAccessibleName(QStringLiteral("Refresh whole-screen OCR"));refresh_button->setToolTip(QStringLiteral("Ctrl+Alt+G. Read every enabled monitor once."));
        read_button->setAccessibleName(QStringLiteral("Open the separate reading document"));
        status_label=new QLabel(QStringLiteral("Ready. Press Refresh or Ctrl+Alt+G. Capture and OCR are stopped."));status_label->setWordWrap(true);
        status_label->setTextFormat(Qt::PlainText);status_label->setAccessibleName(status_label->text());layout->addWidget(status_label);
        continuous=new QCheckBox(QStringLiteral("Continuous"));continuous->setAccessibleName(QStringLiteral("Continuous refresh, unavailable in this prototype"));continuous->setChecked(false);continuous->setEnabled(false);layout->addWidget(continuous);
        auto* explanation=new QLabel(QStringLiteral("Continuous refresh is unavailable in this prototype. Refresh creates a new snapshot."));explanation->setWordWrap(true);layout->addWidget(explanation);
        screenshots=new QCheckBox(QStringLiteral("Allow &screenshots (testing)"));screenshots->setAccessibleName(QStringLiteral("Allow screenshots of OkuRead for testing"));
        screenshots->setAccessibleDescription(QStringLiteral("Off at startup. Allows your capture tools to include the overlay and reading text. OkuRead saves nothing. Refresh temporarily excludes its windows to avoid recognizing its own text."));layout->addWidget(screenshots);
        on_screen=new QCheckBox(QStringLiteral("Read &words on screen"));on_screen->setAccessibleName(QStringLiteral("Read replacement words on the desktop with a screen reader"));
        on_screen->setAccessibleDescription(QStringLiteral("Lets a screen reader target the words where they are drawn. Clicks on replacement words stay in OkuRead while enabled; other desktop areas pass through. Turn off to click the application beneath those words."));layout->addWidget(on_screen);
        auto* on_screen_help=new QLabel(QStringLiteral("On-screen reading holds clicks on replacement words. Turn it off to click through those words. Other screen areas pass through."));on_screen_help->setWordWrap(true);layout->addWidget(on_screen_help);
        auto* options_button=new QPushButton(QStringLiteral("&Options…"));layout->addWidget(options_button);
        auto* bottom=new QHBoxLayout;bottom_row=bottom;
        close_button=new QPushButton(QStringLiteral("&Close overlay"));close_button->setAccessibleName(QStringLiteral("Close overlay and stop OCR; keep OkuRead in the tray"));
        auto* quit_controls=new QPushButton(QStringLiteral("&Quit OkuRead"));quit_controls->setAccessibleName(QStringLiteral("Quit OkuRead"));
        bottom->addWidget(close_button);bottom->addWidget(quit_controls);static_cast<QVBoxLayout*>(controls->layout())->addLayout(bottom);
        auto* help=new QLabel(QStringLiteral("Ctrl+Alt+G: Refresh · Ctrl+Alt+O: Controls · Ctrl+Alt+T: Reading view\nClose hides this overlay; OkuRead stays in the tray."));help->setWordWrap(true);layout->addWidget(help);
        reading=std::make_unique<ReadingView>(ReadingView::Actions{
            [&] { owner.refresh(); },[&] { update_reading();if(reading->review())announce(QStringLiteral("Uncertain OCR is included for manual verification. It may be wrong.")); },
             [&] { reading_closed=true;owner.close_overlay(); },[&](int direction) { if(direction>0)font_size->stepUp();else font_size->stepDown(); },[&] { announce(QStringLiteral("The reading action failed. The snapshot is retained; use Read document to retry.")); },[&] {
                 if(!reading_dirty || reading_update_queued)return;reading_update_queued=true;
                 QTimer::singleShot(0,&owner,[this] { reading_update_queued=false;if(reading_dirty) { reading_dirty=false;update_reading(); } });
             },[&] { queue_exclusions(); }});
        options=std::make_unique<Options>(controls.get());options->setWindowFlag(Qt::WindowStaysOnTopHint);options->setWindowTitle(QStringLiteral("OkuRead — options"));options_content=scroll_content(options.get());auto* form=new QFormLayout(options_content);options_form=form;
        keep=new QCheckBox(QStringLiteral("Warm models"));keep->setChecked(true);keep->setAccessibleName(QStringLiteral("Keep GPU models ready after reading"));keep->setAccessibleDescription(QStringLiteral("Uses GPU memory for quicker Refresh. It does not run background capture or OCR."));form->addRow(keep);
        budget=new QSpinBox;budget->setRange(512,8192);budget->setSingleStep(256);budget->setSuffix(QStringLiteral(" MiB"));budget->setValue(1536);budget->setAccessibleName(QStringLiteral("Maximum warm-model GPU memory budget per GPU"));form->addRow(QStringLiteral("Warm memory &budget per GPU"),budget);
        font_size=new QSpinBox;font_size->setRange(12,72);font_size->setValue(std::max(12,QApplication::font().pointSize()));font_size->setSuffix(QStringLiteral(" pt"));font_size->setAccessibleName(QStringLiteral("Interface and reading text size"));form->addRow(QStringLiteral("&Text size"),font_size);
        prepare_button=new QPushButton(QStringLiteral("&Prepare models"));prepare_button->setAccessibleName(QStringLiteral("Prepare pinned local OCR models"));prepare_button->setAccessibleDescription(QStringLiteral("Prepares the pinned GPU models. No screen capture. GPU-intensive work starts only when pressed."));form->addRow(prepare_button);
        auto* privacy=new QLabel(QStringLiteral("All processing stays on this device. Screen images and recognized text are not saved. Password or unresponsive windows are masked conservatively. Canvas secrets cannot be identified reliably.\nThis is an experimental one-shot prototype. Snapshot text may contain OCR errors; verify numbers and uncertain readings against their source."));privacy->setWordWrap(true);form->addRow(privacy);
        auto* quit_button=new QPushButton(QStringLiteral("&Quit OkuRead"));auto* options_close=new QPushButton(QStringLiteral("&Close options"));form->addRow(quit_button);form->addRow(options_close);
        for(auto* label:options_content->findChildren<QLabel*>())label->setWordWrap(true);
        QObject::connect(refresh_button,&QPushButton::clicked,&owner,[&] { owner.refresh(); });
        QObject::connect(close_button,&QPushButton::clicked,&owner,[&] { owner.close_overlay(); });
        QObject::connect(quit_controls,&QPushButton::clicked,&owner,[&] { owner.quit(); });
        QObject::connect(read_button,&QPushButton::clicked,&owner,[&] { show_reading(); });
        QObject::connect(options_button,&QPushButton::clicked,&owner,[&] { fit_window(options.get(),options_content);options->show();options->raise();options->activateWindow();if(!apply_capture_policy()) { exclusion_ok=false;announce(QStringLiteral("Capture exclusion could not be restored. OCR is disabled.")); }update_exclusions(); });
        QObject::connect(options_close,&QPushButton::clicked,options.get(),&QDialog::hide);
        QObject::connect(quit_button,&QPushButton::clicked,&owner,[&] { owner.quit(); });
        QObject::connect(prepare_button,&QPushButton::clicked,&owner,[&] { owner.prepare(); });
        QObject::connect(font_size,&QSpinBox::valueChanged,&owner,[&](int size) { apply_font(size);save_preferences(); });
        QObject::connect(keep,&QCheckBox::toggled,&owner,[&] { residency();save_preferences(); });
        QObject::connect(budget,&QSpinBox::valueChanged,&owner,[&] { residency();save_preferences(); });
        QObject::connect(screenshots,&QCheckBox::toggled,&owner,[&] {
            if(!apply_capture_policy()) {
                const QSignalBlocker blocker(screenshots);screenshots->setChecked(false);exclusion_ok=apply_capture_policy();
                announce(QStringLiteral("The screenshot setting could not be applied. Screenshots are off; Refresh requires verified capture exclusion."));return;
            }
            announce(screenshots->isChecked()?QStringLiteral("Screenshots enabled for testing. Your capture tool can include OkuRead text. OkuRead saves nothing."):QStringLiteral("Screenshots of OkuRead disabled. Its windows are excluded from capture."));
        });
        QObject::connect(on_screen,&QCheckBox::toggled,&owner,[&](bool enabled) {
            bool okay=true;for(auto& canvas:canvases)okay=canvas->set_reading_target(enabled) && okay;
            if(!okay) { const QSignalBlocker blocker(on_screen);on_screen->setChecked(false);for(auto& canvas:canvases)canvas->hide();canvases.clear();++measurements.visual_failures;announce(QStringLiteral("On-screen reading is unavailable. The complete snapshot is retained in Read document."));return; }
            if(!apply_capture_policy()) { exclusion_ok=false;announce(QStringLiteral("Capture exclusion could not be restored. OCR is disabled."));return; }update_exclusions();raise_surfaces();
            announce(enabled?QStringLiteral("On-screen reading enabled. Point your screen reader at replacement words. Clicks on those words stay in OkuRead; other areas pass through."):QStringLiteral("On-screen reading disabled. Clicks and scrolling pass through replacement words."));
        });
        new QShortcut(QKeySequence(Qt::Key_Escape),controls.get(),[&] { owner.close_overlay(); });
        watchdog.setSingleShot(true);QObject::connect(&watchdog,&QTimer::timeout,&owner,[&] { fail_worker(QStringLiteral("The OCR worker stopped responding. Its process was stopped. Refresh starts a clean worker.")); });
        progress_timer.setSingleShot(true);QObject::connect(&progress_timer,&QTimer::timeout,&owner,[&] { if(!pending_progress.isEmpty()) { status_label->setText(pending_progress);pending_progress.clear(); } });
        worker.setProgram(QCoreApplication::applicationDirPath()+QStringLiteral("/oku_read_worker.exe"));worker.setProcessChannelMode(QProcess::SeparateChannels);
        worker.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags|=CREATE_NO_WINDOW; });
        QObject::connect(&worker,&QProcess::started,&owner,[&] { assign_job(); });
        QObject::connect(&worker,&QProcess::readyReadStandardOutput,&owner,[&] { receive(); });
        QObject::connect(&worker,&QProcess::readyReadStandardError,&owner,[&] { worker.readAllStandardError(); });
        QObject::connect(&worker,&QProcess::errorOccurred,&owner,[&](QProcess::ProcessError error) { if(error==QProcess::FailedToStart)fail_worker(QStringLiteral("The local OCR worker could not start. Check that the prototype files are together.")); });
        QObject::connect(&worker,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&owner,[&](int code,QProcess::ExitStatus) {
            ready=false;watchdog.stop();worker_deadline.cancel();incoming.clear();if(job){CloseHandle(job);job=nullptr;}
            if(quitting) { QCoreApplication::quit();return; }
            if(stopping) { stopping=false;if(outgoing) { const auto command=*outgoing;dispatch(command); }return; }
            if(active || preparing)fail_worker(code==3?QStringLiteral("The GPU worker was stopped after an uncertain completion. Refresh starts a clean worker."):QStringLiteral("The OCR worker exited. Refresh starts a clean worker."));
        });
        if(!fixture) {
            const QSignalBlocker keep_block(keep),budget_block(budget),font_block(font_size);
            if(!isolated) {
            QSettings settings;keep->setChecked(settings.value(QStringLiteral("keepModels"),true).toBool());budget->setValue(std::clamp(settings.value(QStringLiteral("warmBudgetMiB"),1536).toInt(),512,8192));
            font_size->setValue(std::clamp(settings.value(QStringLiteral("textSize"),font_size->value()).toInt(),12,72));
            }
            const auto window=reinterpret_cast<HWND>(controls->winId());
            exclusion_ok=apply_capture_policy();
            session_notifications=session_known && WTSRegisterSessionNotification(window,NOTIFY_FOR_THIS_SESSION)!=FALSE;
            desktop_available=session_known && desktop_session_available(desktop_session);
            foreground=GetForegroundWindow();
            const bool read=isolated || RegisterHotKey(window,read_hotkey,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'G')!=FALSE;
            const bool focus=isolated || RegisterHotKey(window,controls_hotkey,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'O')!=FALSE;
            const bool reader=isolated || RegisterHotKey(window,reading_hotkey,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'T')!=FALSE;
            hotkeys_ok=read && focus && reader;
            if(!isolated) {
            menu=std::make_unique<QMenu>();menu->addAction(QStringLiteral("Refresh screen"),&owner,[&] { owner.refresh(); });menu->addAction(QStringLiteral("Show controls"),&owner,[&] { owner.show_controls(); });
            menu->addAction(QStringLiteral("Read snapshot text"),&owner,[&] { show_reading(); });menu->addSeparator();menu->addAction(QStringLiteral("Quit OkuRead"),&owner,[&] { owner.quit(); });
            tray=std::make_unique<QSystemTrayIcon>(QApplication::style()->standardIcon(QStyle::SP_FileDialogDetailedView));tray->setToolTip(QStringLiteral("OkuRead — one-shot OCR"));tray->setContextMenu(menu.get());tray->show();
            QObject::connect(tray.get(),&QSystemTrayIcon::activated,&owner,[&](QSystemTrayIcon::ActivationReason why) { if(why==QSystemTrayIcon::Trigger || why==QSystemTrayIcon::DoubleClick)owner.show_controls(); });
            }
            if(!read || !focus || !reader)announce(QStringLiteral("A keyboard shortcut is already in use. The on-screen controls remain available."));
            if(!exclusion_ok)announce(QStringLiteral("Capture exclusion could not be established. OCR is disabled."));
            if(!session_notifications)announce(QStringLiteral("Windows session notifications are unavailable. OCR is disabled."));
            qApp->installNativeEventFilter(&owner);
        }
        apply_font(font_size->value());qApp->installEventFilter(&owner);
    }
    ~Impl() {
        worker.blockSignals(true);QObject::disconnect(&worker,nullptr,nullptr,nullptr);QCoreApplication::removePostedEvents(&owner,QEvent::MetaCall);
        qApp->removeEventFilter(&owner);
        if(!fixture) { qApp->removeNativeEventFilter(&owner);const auto window=reinterpret_cast<HWND>(controls->winId());if(session_notifications)WTSUnRegisterSessionNotification(window);if(!isolated) { UnregisterHotKey(window,read_hotkey);UnregisterHotKey(window,controls_hotkey);UnregisterHotKey(window,reading_hotkey); } }
        if(worker.state()!=QProcess::NotRunning) { worker.kill();worker.waitForFinished(1000); }if(job) { CloseHandle(job);job=nullptr; }worker_deadline.cancel();
    }
    void announce(const QString& message) noexcept {
        Phase phase(*this,4);
        try {
            progress_timer.stop();pending_progress.clear();
            if(fixture && std::exchange(faults.announcement_failure,false))throw std::runtime_error("Injected generated announcement failure.");
            status_label->setText(message);status_label->setAccessibleName(message);
            if(desktop_available) { ++measurements.announcements;QAccessibleAnnouncementEvent event(status_label,message);QAccessible::updateAccessibility(&event); }
        }catch(...) { ++measurements.announcement_failures; }
    }
    void progress(const QString& message) {
        ++measurements.progress_messages;
        // Runtime progress is represented by the stable "reading/preparing"
        // state. Packet-level implementation messages must not generate label
        // name-change events or occupy a reader's speech queue.
        if(fixture) { pending_progress=message;if(!progress_timer.isActive())progress_timer.start(250); }
    }
    void hide_surfaces() noexcept {
        controls->hide();reading->hide();options->hide();for(auto& canvas:canvases)canvas->hide();
    }
    void update_exclusions() noexcept {
        if(canvases.empty() || !reading || !options)return;
        try {
            QVector<QRect> blocked;
            for(const auto window:{reinterpret_cast<HWND>(controls->winId()),reinterpret_cast<HWND>(options->winId()),reinterpret_cast<HWND>(reading->handle())}) {
                RECT rectangle{};if(IsWindowVisible(window) && !IsIconic(window) && GetWindowRect(window,&rectangle))blocked.push_back(QRect(rectangle.left,rectangle.top,rectangle.right-rectangle.left,rectangle.bottom-rectangle.top));
            }
            QVector<QPointer<Canvas>> held;for(const auto& canvas:canvases)held.push_back(canvas.get());
            for(const auto& canvas:held) {
                if(!canvas || canvas->exclude_own_windows(blocked) || !canvas)continue;
                canvas->hide();std::erase_if(canvases,[&](const auto& current) { return current.get()==canvas.data(); });++measurements.visual_failures;
            }
        }catch(...) { for(auto& canvas:canvases)canvas->hide();canvases.clear();++measurements.visual_failures; }
    }
    void queue_exclusions() {
        if(exclusions_pending)return;exclusions_pending=true;
        QTimer::singleShot(0,&owner,[this] { exclusions_pending=false;update_exclusions(); });
    }
    void raise_surfaces() {
        for(const auto window:{reinterpret_cast<HWND>(controls->winId()),reinterpret_cast<HWND>(options->winId()),reinterpret_cast<HWND>(reading->handle())})
            if(IsWindowVisible(window))SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    }
    bool apply_capture_policy(bool before_capture=false) {
        screenshots->setEnabled(!before_capture && !active && !outgoing);
        if(fixture && QGuiApplication::platformName()!=QStringLiteral("windows"))return true;
        const DWORD wanted=screenshots->isChecked() && !before_capture && !active && !outgoing?WDA_NONE:WDA_EXCLUDEFROMCAPTURE;
        bool okay=capture_affinity(controls.get(),wanted);
        okay=capture_affinity(reinterpret_cast<HWND>(reading->handle()),wanted) && okay;okay=capture_affinity(options.get(),wanted) && okay;
        for(auto& canvas:canvases)okay=capture_affinity(canvas.get(),wanted) && okay;
        return okay;
    }
    void palette_changed() {
        if(palette_pending || canvases.empty())return;palette_pending=true;
        QTimer::singleShot(0,&owner,[this] { palette_pending=false;for(auto& canvas:canvases)canvas->recolor(); });
    }
    bool can_start() {
        if(!fixture) {
            if(!session_notifications) { announce(QStringLiteral("OCR is disabled because Windows session notifications are unavailable."));return false; }
            desktop_available=desktop_session_available(desktop_session);
        }
        if(!desktop_available) { owner.close_overlay();announce(QStringLiteral("The Windows session is locked, disconnected or unavailable. Refresh after returning to your desktop."));return false; }return true;
    }
    void apply_font(int size) {
        auto font=QApplication::font();font.setPointSize(size);controls->setFont(font);options->setFont(font);if(!reading->set_font(size,font.family()))announce(QStringLiteral("The requested reading font could not be applied. The previous document remains available."));
        const auto* screen=controls->screen();const auto available=screen?screen->availableGeometry().width():800;
        for(auto* row:{action_row,bottom_row}) {
            row->setDirection(QBoxLayout::LeftToRight);row->invalidate();
            if(row->minimumSize().width()>available)row->setDirection(QBoxLayout::TopToBottom);
        }
        options_form->setRowWrapPolicy(QFormLayout::WrapAllRows);
        controls_content->layout()->invalidate();options_content->layout()->invalidate();
        fit_window(controls.get(),controls_content);fit_window(options.get(),options_content);
    }
    void save_preferences() { if(fixture || isolated)return;QSettings settings;settings.setValue(QStringLiteral("keepModels"),keep->isChecked());settings.setValue(QStringLiteral("warmBudgetMiB"),budget->value());settings.setValue(QStringLiteral("textSize"),font_size->value()); }
    void send(const ipc::Command& command) {
        if(!ready)return;const auto bytes=ipc::packet(command.kind,ipc::encode(command));
        if(worker.bytesToWrite()>65536 || worker.write(reinterpret_cast<const char*>(bytes.data()),static_cast<qint64>(bytes.size()))!=static_cast<qint64>(bytes.size()))
            fail_worker(QStringLiteral("The worker command channel failed. Refresh starts a clean worker."));
    }
    void residency() { send({ipc::Kind::residency,{},0,(static_cast<unsigned>(budget->value())<<8)|(keep->isChecked()?1U:0U)}); }
    void assign_job() {
        if(job) { CloseHandle(job);job=nullptr; }job=CreateJobObjectW(nullptr,nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        const auto process=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(worker.processId()));
        const bool assigned=job && process && SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)) && AssignProcessToJobObject(job,process);
        if(process)CloseHandle(process);if(!assigned)fail_worker(QStringLiteral("The isolated worker lifetime could not be secured. OCR did not start."));
    }
    void dispatch(const ipc::Command& command) {
        outgoing=command;
        if(stopping)return;
        if(ready) { send(command);outgoing.reset();const auto timeout=command.kind==ipc::Kind::prepare?600000:fixture && faults.request_deadline_ms?static_cast<int>(std::clamp(faults.request_deadline_ms,100U,30000U)):30000;watchdog.start(timeout);if(worker.processId())worker_deadline.arm(static_cast<std::uint32_t>(worker.processId()),std::chrono::milliseconds(timeout));return; }
        if(worker.state()==QProcess::NotRunning) {
            incoming.clear();worker.setArguments(fixture || isolated?QStringList{fixture && faults.invalid_result?QStringLiteral("--invalid-protocol-fixture"):stall_fixture?chatty_fixture?QStringLiteral("--chatty-protocol-fixture"):QStringLiteral("--stalled-protocol-fixture"):QStringLiteral("--protocol-fixture")}:
                QStringList{QStringLiteral("--parent-pid"),QString::number(QCoreApplication::applicationPid())});
            worker.start();watchdog.start(10000);
        }
    }
    void start(RequestToken token) {
        if(!session.accepts(token) || quitting) { abandon(token);return; }
        active=token;announce(QStringLiteral("Reading every enabled monitor once…"));
        if(fixture && faults.before_dispatch) { auto injected=std::exchange(faults.before_dispatch,{});injected(); }
        if(active!=token || !session.accepts(token) || quitting) { abandon(token);return; }
        dispatch({ipc::Kind::read,token,reinterpret_cast<std::uint64_t>(foreground),0});
    }
    void abandon(RequestToken token) {
        // Retire a start effect that never reached the worker, so a later
        // Refresh cannot wait forever for a completion no process can send.
        if(active==token) { completion(token,false);return; }
        const auto effects=session.completed(token,false,false);if(effects.start)start(*effects.start);
    }
    void completion(RequestToken token,bool success) {
        if(active!=token)return;active.reset();watchdog.stop();worker_deadline.cancel();const auto effects=session.completed(token,success,success);
        if(effects.start)start(*effects.start);else if(!apply_capture_policy()) { exclusion_ok=false;announce(QStringLiteral("The screenshot setting could not be restored. Close and reopen OkuRead before another capture.")); }
    }
    void clear_snapshot(bool revoke=false) noexcept {
        Phase phase(*this,5);
        snapshot.reset();captured_at.clear();reading_dirty=false;
        try {
            if(fixture && faults.before_clear) { auto injected=std::exchange(faults.before_clear,{});injected(); }
            canvases.clear();layout_measurements.clear();measurements.planned_words=0;measurements.cluster_omitted_words=0;if(revoke)clear_render_cache();
            const bool deferred=reading->mutation_active();
            if(!reading->set_document({}) && !deferred)++measurements.stream_failures;
            snapshot_label->setText(QStringLiteral("No snapshot. Refresh to read the screen."));reading->set_title(QStringLiteral("OkuRead — reading view — no snapshot; Refresh to read"));
        }catch(...) { reading->hide();reading->set_document({});canvases.clear();layout_measurements.clear();if(revoke)clear_render_cache(); }
    }
    void fail_worker(const QString& reason) noexcept {
        const auto old=active;active.reset();preparing=false;prepare_button->setEnabled(true);outgoing.reset();watchdog.stop();ready=false;
        const auto revoked=session.close();Q_UNUSED(revoked);
        if(old) { const auto effects=session.completed(*old,false,false);Q_UNUSED(effects); }
        draining_prepare.reset();
        if(worker.state()!=QProcess::NotRunning) { stopping=true;worker.kill(); }
        reading->hide();for(auto& canvas:canvases)canvas->hide();clear_snapshot(true);announce(reason);
        if(!apply_capture_policy())exclusion_ok=false;
    }
    void receive() {
        if(receiving)return;QScopedValueRollback receiving_guard(receiving,true);
        if(stopping) { worker.readAllStandardOutput();return; }
        incoming+=worker.readAllStandardOutput();if(incoming.size()>ipc::maximum_payload+65536) { fail_worker(QStringLiteral("The worker exceeded the message limit."));return; }
        unsigned stage=1;size_t payload_bytes{},failure_offset{};
        const auto rejected=[&](unsigned code) {
            measurements.last_failure_stage=stage;measurements.last_failure_code=code;
            measurements.last_failure_offset=static_cast<unsigned>(failure_offset);measurements.last_failure_bytes=static_cast<unsigned>(payload_bytes);
            if(stage==1 || stage==2 || stage==6) { ++measurements.protocol_failures;fail_worker(QStringLiteral("The OCR result could not be decoded safely. Refresh starts a clean worker.")); }
            else fail_worker(QStringLiteral("OkuRead could not accept the OCR result. Refresh starts a clean request."));
            numeric_state();
        };
        try {
            while(incoming.size()>=static_cast<qsizetype>(sizeof(ipc::Header))) {
                stage=1;failure_offset=0;payload_bytes=0;
                ipc::Header header{};std::memcpy(&header,incoming.constData(),sizeof(header));
                payload_bytes=header.bytes;
                if(header.magic!=ipc::magic || header.bytes>ipc::maximum_payload)throw std::runtime_error("Invalid worker packet.");
                const auto size=static_cast<qsizetype>(sizeof(header))+header.bytes;if(incoming.size()<size)return;
                const auto payload=incoming.mid(sizeof(header),header.bytes);incoming.remove(0,size);
                ipc::Reader reader{std::as_bytes(std::span(payload.constData(),static_cast<size_t>(payload.size())))};
                const auto kind=static_cast<ipc::Kind>(header.kind);
                if(kind==ipc::Kind::result) {
                    stage=2;Snapshot result;
                    try { result=decode_snapshot(reader); }catch(...) { failure_offset=reader.offset;throw; }
                    const auto token=result.token;stage=3;
                    if(session.accepts(token) && active==token) {
                        snapshot=std::make_shared<const Snapshot>(std::move(result));captured_at=QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
                        ++measurements.accepted_results;measurements.result_words=0;measurements.drawable_words=0;
                        for(const auto& page:snapshot->pages)for(const auto& word:page.words) { ++measurements.result_words;measurements.drawable_words+=word.can_draw(); }
                        stage=4;const auto held=snapshot;
                        try { publish(); }
                        catch(...) {
                            ++measurements.publication_failures;measurements.last_failure_stage=4;measurements.last_failure_code=99;
                            measurements.last_failure_offset=static_cast<unsigned>(reader.offset);measurements.last_failure_bytes=static_cast<unsigned>(payload_bytes);
                            // A valid decoded snapshot is independent of visual
                            // publication. Do not kill its worker or erase its
                            // document under the protocol-corruption path.
                            for(auto& canvas:canvases)canvas->hide();canvases.clear();layout_measurements.clear();
                            if(snapshot==held && session.accepts(token) && !quitting) {
                                try { reading_failed=!update_reading();snapshot_label->setText(QStringLiteral("Snapshot at %1 — screen changes are not tracked").arg(captured_at)); }catch(...) { reading_failed=true;reading->hide(); }
                                announce(QStringLiteral("OCR completed, but some visual text could not be displayed. The accepted snapshot is retained. Choose Read document to read it or retry."));
                            }
                            numeric_state();
                        }
                    }
                    stage=5;completion(token,true);continue;
                }
                stage=6;RequestToken token;std::string message;
                try { token=reader.token();message=reader.text();reader.end(); }catch(...) { failure_offset=reader.offset;throw; }
                stage=7;
                if(kind==ipc::Kind::ready) {
                    ready=true;residency();if(outgoing) { const auto command=*outgoing;outgoing.reset();dispatch(command); }else watchdog.stop();continue;
                }
                if(kind==ipc::Kind::prepared) { if(preparing && token==prepare_token) { preparing=false;prepare_button->setEnabled(true);watchdog.stop();worker_deadline.cancel();announce(safe_status(message)); }continue; }
                if(kind==ipc::Kind::cancelled || kind==ipc::Kind::failure) {
                    if(draining_prepare==token) { draining_prepare.reset();if(!active)worker_deadline.cancel(); }
                    if(preparing && token==prepare_token) { preparing=false;prepare_button->setEnabled(true);watchdog.stop();announce(safe_status(message)); }
                    const bool current=session.accepts(token);completion(token,false);if(current || (!active && kind==ipc::Kind::cancelled))announce(safe_status(message));continue;
                }
                if(kind!=ipc::Kind::status) { stage=6;throw std::runtime_error("Unknown worker event."); }
                if(session.accepts(token) || (preparing && token==prepare_token)) {
                    progress(safe_status(message));
                } else if(token==RequestToken{} && !active && !preparing)progress(safe_status(message));
            }
        } catch(const std::exception& error) { rejected(snapshot_error_code(error.what())); }
        catch(...) { rejected(99); }
        if(worker.bytesAvailable()>0)QTimer::singleShot(0,&owner,[this] { receive(); });
    }
    void remember_source() {
        if(fixture || isolated)return;const auto window=GetAncestor(GetForegroundWindow(),GA_ROOT);DWORD pid{};GetWindowThreadProcessId(window,&pid);
        if(window && pid!=GetCurrentProcessId())foreground=window;
    }
    void publish() {
        Phase phase(*this,2);
        QElapsedTimer timer;timer.start();const auto held=snapshot;if(!held)return;
        const auto current=[&] { return snapshot==held && session.accepts(held->token) && !quitting; };
        canvases.clear();layout_measurements.clear();measurements.planned_words=0;measurements.cluster_omitted_words=0;
        ClusterBudget cluster_budget;size_t accepted{},uncertain_count{};bool layout_limited=false,visual_limited=false;
        const auto visual_failure=[&](unsigned stage,unsigned detail) {
            const auto native_error=GetLastError();if(isolated) { const auto window=reinterpret_cast<HWND>(controls->winId());SetPropW(window,L"OkuReadPrototype.VisualFailureStage",reinterpret_cast<HANDLE>(UINT_PTR(stage)));SetPropW(window,L"OkuReadPrototype.VisualFailureDetail",reinterpret_cast<HANDLE>(UINT_PTR(detail)));SetPropW(window,L"OkuReadPrototype.VisualFailureError",reinterpret_cast<HANDLE>(UINT_PTR(native_error))); }
            ++measurements.visual_failures;visual_limited=true;
        };
        reading_failed=!update_reading();if(!current())return;
        if(fixture && faults.during_publication) { auto injected=std::exchange(faults.during_publication,{});injected();if(!current()) { reading->set_document({});return; } }
        for(const auto& page:held->pages) {
            for(const auto& word:page.words)if(word.can_read())++accepted;else ++uncertain_count;
            if((fixture && QGuiApplication::platformName()!=QStringLiteral("windows")) || std::none_of(page.words.begin(),page.words.end(),[](const SnapshotWord& w) { return w.can_draw(); }))continue;
            unsigned visual_stage{},visual_detail{};
            try {
            visual_stage=1;const auto plan=build_render_plan(page,QApplication::palette());
            LayoutMeasurement layout{plan.complete,plan.preparation_ms,plan.stage_ms,plan.shaped_words,plan.shape_cache_hits,
                static_cast<unsigned>(std::count_if(plan.glyphs.begin(),plan.glyphs.end(),[](const Glyph& glyph) { return glyph.drawable; }))};
            measurements.planned_words+=layout.drawable_words;layout_measurements.push_back(layout);
            if(!plan.complete) { layout_limited=true;if(isolated)SetPropW(reinterpret_cast<HWND>(controls->winId()),L"OkuReadPrototype.VisualFailureStage",reinterpret_cast<HANDLE>(UINT_PTR(1)));continue; }
            auto clusters=build_overlay_clusters(page,plan,cluster_budget);measurements.cluster_omitted_words+=clusters.omitted_words;
            layout_measurements.back().cluster_preparation_ms=clusters.preparation_ms;
            if(clusters.omitted_words)layout_limited=true;
            for(auto& cluster:clusters.clusters) {
            try {
            auto canvas=std::make_unique<Canvas>(Canvas::Surface::shaped_plates);canvas->reading_target=on_screen->isChecked();
            if(!canvas->prepare(std::move(cluster.page),std::move(cluster.plan))) { visual_limited=true;continue; }
            if(!current())return;
            auto& measured=layout_measurements.back();measured.accessible_characters+=static_cast<unsigned>(canvas->spatial.text.size());measured.accessibility_ms+=canvas->accessibility_ms;measured.documents+=static_cast<unsigned>(canvas->accessible_document_count());
            if(!current())return;
            if(fixture && std::exchange(faults.visual_failure,false))throw std::runtime_error("Injected generated placement failure.");
            visual_stage=2;if(!canvas->position_native()) { visual_detail=canvas->native_failure_stage;throw std::runtime_error("The snapshot overlay cannot be excluded from capture."); }
            visual_stage=3;if(fixture)canvas->setAttribute(Qt::WA_DontShowOnScreen);canvas->show();if(!current())return;
            visual_stage=4;if(!canvas->position_native()) { visual_detail=canvas->native_failure_stage;throw std::runtime_error("The snapshot overlay could not be placed safely."); }
            if(!current())return;if(diagnostic_window)SetPropW(reinterpret_cast<HWND>(canvas->winId()),L"OkuReadPrototype.Kind",reinterpret_cast<HANDLE>(UINT_PTR(4)));canvases.push_back(std::move(canvas));
            }catch(...) { visual_failure(visual_stage,visual_detail);if(!current())return; }
            }
            }catch(...) { visual_failure(visual_stage,visual_detail);if(!current())return; }
        }
        if(!current())return;
        // Apply holes once per publication rather than rescanning every window
        // after each cluster. Provider callbacks may close/replace the session.
        update_exclusions();if(!current())return;
        for(size_t i=0;i<canvases.size();++i) { canvases[i]->publish_accessibility();if(!current())return; }
        raise_surfaces();if(!current())return;
        snapshot_label->setText(QStringLiteral("Snapshot at %1 — screen changes are not tracked").arg(captured_at));
        const auto presentation=presentation_state();
        auto message=QStringLiteral("Snapshot ready. Readable words: %1. Aligned replacement candidates: %2. Read document contains the complete accepted text. Capture and OCR are stopped.").arg(accepted).arg(presentation.visible_plate_candidates);
        if(accepted && !presentation.visible_plate_candidates)message+=QStringLiteral(" No aligned words could be placed safely; use Read document.");
        if(uncertain_count)message+=QStringLiteral(" %1 uncertain words are hidden; review them explicitly in reading view.").arg(uncertain_count);
        if(held->masked_monitors)message+=QStringLiteral(" Sensitive or unresponsive window regions were masked.");
        if(layout_limited || visual_limited)message+=QStringLiteral(" Some visual text is unavailable; the complete accepted snapshot is retained in Read document.");
        if(reading_failed)message+=QStringLiteral(" The reading document could not display the snapshot. Choose Read document to retry; the accepted snapshot is retained.");
        measurements.publication_ms=timer.nsecsElapsed()/1e6;announce(message);
    }
    bool update_reading() {
        Phase phase(*this,3);
        if(reading->mutation_active()) { reading_dirty=true;return true; }
        const auto held=snapshot;
        reading->set_title(held?QStringLiteral("OkuRead — reading view — snapshot at %1; Refresh to update").arg(captured_at):QStringLiteral("OkuRead — reading view — no snapshot; Refresh to read"));
        if(snapshot!=held)return false;
        if(fixture && std::exchange(faults.stream_failure,false))reading->fixture_fail_next_stream();
        const bool okay=reading->set_document(held?reading_text(*held,reading->review()):QString{});
        if(snapshot!=held) { reading->set_document({});return false; }
        if(!okay) { ++measurements.stream_failures;reading->hide(); }return okay;
    }
    void show_reading() {
        if(fixture || !desktop_available)return;
        if(!snapshot) { owner.show_controls();announce(QStringLiteral("No snapshot yet. Use Refresh to read the screen."));return; }
        const auto held=snapshot;const auto current=[&] { return snapshot==held && session.accepts(held->token) && !closing && !quitting; };
        if((reading_failed || reading->document().isEmpty()) && !update_reading()) { if(current())announce(QStringLiteral("The snapshot is retained, but the reading document is unavailable. Use Read document to retry."));return; }
        if(!current())return;remember_source();reading_closed=false;const bool shown=reading->show();if(!current())return;
        if(!shown) { announce(QStringLiteral("The reading document could not be displayed. Its snapshot is retained."));return; }
        update_exclusions();if(!current())return;raise_surfaces();if(!current())return;
        if(!reading->measurement().foreground || !reading->measurement().child_focus)announce(QStringLiteral("Reading document opened. Use Alt+Tab to focus OkuRead's reading view."));
    }
};
Shell::Shell(bool fixture,bool isolated):impl_(std::make_unique<Impl>(*this,fixture,isolated)) { }
Shell::~Shell()=default;
void Shell::show_controls(bool activate) {
    auto& p=*impl_;if(p.fixture || !p.desktop_available)return;
    p.remember_source();
    p.controls->show();
    if(const auto* screen=p.controls->screen()) {
        const auto area=screen->availableGeometry();auto geometry=p.controls->frameGeometry();
        if(!p.positioned) { geometry.moveCenter(area.center());p.positioned=true; }
        geometry.moveLeft(std::clamp(geometry.left(),area.left(),std::max(area.left(),area.right()-geometry.width()+1)));
        geometry.moveTop(std::clamp(geometry.top(),area.top(),std::max(area.top(),area.bottom()-geometry.height()+1)));p.controls->move(geometry.topLeft());
    }
    p.update_exclusions();
    if(activate) { p.controls->raise();p.controls->activateWindow();p.refresh_button->setFocus(Qt::ShortcutFocusReason); }
}
void Shell::refresh() {
    Impl::Phase phase(*impl_,1);
    auto& p=*impl_;if(p.quitting)return;
    if(p.closing) { QTimer::singleShot(0,this,[this] { refresh(); });return; }
    const auto before=p.session.request_token();
    if(!p.can_start() || p.session.request_token()!=before)return;
    if(!p.exclusion_ok) { p.announce(QStringLiteral("OCR is disabled because capture exclusion is unavailable."));return; }
    if(p.preparing) { p.announce(QStringLiteral("Model preparation is running. Press Close overlay to cancel, or Refresh after it finishes."));return; }
    p.remember_source();
    if(!p.apply_capture_policy(true)) { p.exclusion_ok=false;p.announce(QStringLiteral("Capture exclusion could not be verified. OCR did not start."));return; }
    if(p.session.request_token()!=before)return;
    const bool reading_visible=IsWindowVisible(reinterpret_cast<HWND>(p.reading->handle()))!=FALSE;
    const auto effects=p.session.refresh();const auto requested=p.session.request_token();
    const auto current=[&] { return p.session.accepts(requested) && !p.closing && !p.quitting; };
    const auto abandoned=[&] { if(effects.start)p.abandon(*effects.start); };
    p.clear_snapshot();if(!current()) { abandoned();return; }
    p.reading->set_review(false);if(!current()) { abandoned();return; }
    show_controls(false);if(!current()) { abandoned();return; }
    if(reading_visible) {
        p.reading->set_document(QStringLiteral("Reading a new snapshot. The previous snapshot was replaced by Refresh."));
        if(!current()) { if(!p.snapshot)p.reading->set_document({});abandoned();return; }
    }
    if(effects.start)p.start(*effects.start);else { p.send({ipc::Kind::cancel,{},{},0});p.announce(QStringLiteral("Refresh queued. Finishing the previous request safely.")); }
}
void Shell::close_overlay() noexcept {
    Impl::Phase phase(*impl_,6);
    if(impl_->closing)return;QScopedValueRollback guard(impl_->closing,true);QElapsedTimer timer;timer.start();
    auto& p=*impl_;const auto closing=p.active;const auto was_preparing=p.preparing;const auto effects=p.session.close();Q_UNUSED(effects);
    if(p.worker.processId() && (p.active || p.preparing || p.draining_prepare || p.outgoing) && !p.worker_deadline.arm(static_cast<std::uint32_t>(p.worker.processId()),std::chrono::milliseconds(3000)))p.worker.kill();
    p.hide_surfaces();p.measurements.close_hide_ms=timer.nsecsElapsed()/1e6;p.watchdog.stop();p.progress_timer.stop();
    try {
    const bool never_submitted=p.outgoing.has_value();p.outgoing.reset();
    if(never_submitted && p.active) { const auto retired=p.session.completed(*p.active,false,false);Q_UNUSED(retired);p.active.reset(); }
    if(was_preparing && !never_submitted)p.draining_prepare=p.prepare_token;p.preparing=false;p.prepare_button->setEnabled(true);p.send({ipc::Kind::cancel,{},{},0});p.clear_snapshot(true);
    p.announce(p.active || was_preparing?QStringLiteral("Overlay closed. Finishing in-flight GPU work safely."):QStringLiteral("Overlay closed. Capture and OCR are stopped. OkuRead remains in the tray."));
    if(!p.apply_capture_policy())p.exclusion_ok=false;
    const auto closing_prepare=p.draining_prepare;
    QTimer::singleShot(3000,this,[this,closing,closing_prepare] {
        auto& state=*impl_;if((closing && state.active==closing) || (closing_prepare && state.draining_prepare==closing_prepare))
            state.fail_worker(QStringLiteral("The cancelled worker did not drain in time and was stopped. Refresh starts a clean worker."));
    });
    }catch(...) { p.hide_surfaces();p.clear_snapshot(true); }
}
void Shell::prepare() {
    auto& p=*impl_;if(!p.can_start())return;if(p.active || p.preparing || p.draining_prepare) { p.announce(QStringLiteral("Close the active request and let it drain before preparing models."));return; }
    p.preparing=true;p.prepare_token={0,++p.prepare_id};p.prepare_button->setEnabled(false);p.announce(QStringLiteral("Preparing local GPU models. No screen capture."));
    p.dispatch({ipc::Kind::prepare,p.prepare_token,0,0});
}
void Shell::quit() noexcept {
    Impl::Phase phase(*impl_,7);
    auto& p=*impl_;p.quitting=true;p.quit_deadline.arm(GetCurrentProcessId(),std::chrono::milliseconds(5000));if(p.worker.processId())p.worker_deadline.arm(static_cast<std::uint32_t>(p.worker.processId()),std::chrono::milliseconds(3000));close_overlay();const auto effects=p.session.quit();Q_UNUSED(effects);
    if(p.worker.state()==QProcess::NotRunning) { QCoreApplication::quit();return; }
    p.send({ipc::Kind::quit,{},{},0});p.worker.closeWriteChannel();QTimer::singleShot(3000,this,[this] { impl_->worker.kill();QCoreApplication::quit(); });
}
bool Shell::nativeEventFilter(const QByteArray&,void* data,qintptr*) {
    const auto* message=static_cast<MSG*>(data);auto& p=*impl_;
    if(message->message==WM_WTSSESSION_CHANGE && static_cast<DWORD>(message->lParam)==p.desktop_session) {
        switch(message->wParam) {
        case WTS_SESSION_LOCK:case WTS_CONSOLE_DISCONNECT:case WTS_REMOTE_DISCONNECT:case WTS_SESSION_LOGOFF:
            p.desktop_available=false;close_overlay();p.announce(QStringLiteral("Snapshot cleared. The Windows session is locked or disconnected."));break;
        case WTS_SESSION_UNLOCK:case WTS_CONSOLE_CONNECT:case WTS_REMOTE_CONNECT:case WTS_SESSION_DESKTOP_READY:
            p.desktop_available=p.fixture || (p.session_notifications && desktop_session_available(p.desktop_session));
            if(p.desktop_available)p.announce(QStringLiteral("Windows session available. Press Ctrl+Alt+G to create a new snapshot."));break;
        default:break;
        }
    }
    if(message->message==WM_SETTINGCHANGE || message->message==WM_THEMECHANGED || message->message==WM_SYSCOLORCHANGE)p.palette_changed();
    if(message->message==WM_HOTKEY) {
        if(message->wParam==read_hotkey)refresh();else if(message->wParam==controls_hotkey)show_controls();else if(message->wParam==reading_hotkey)p.show_reading();else return false;return true;
    }
    const bool suspend=message->message==WM_POWERBROADCAST && (message->wParam==PBT_APMSUSPEND || message->wParam==PBT_APMRESUMEAUTOMATIC || message->wParam==PBT_APMRESUMESUSPEND);
    const bool display=message->message==WM_DISPLAYCHANGE && (p.fixture || message->hwnd==reinterpret_cast<HWND>(p.controls->winId()));
    if((display || suspend) && qualification_session_open()) {
        close_overlay();p.announce(QStringLiteral("The display or suspended session changed. Refresh to create a new snapshot."));
    }
    return false;
}
bool Shell::eventFilter(QObject* watched,QEvent* event) {
    if(watched==impl_->controls.get() || watched==impl_->options.get()) {
        switch(event->type()) { case QEvent::Move:case QEvent::Resize:case QEvent::Show:case QEvent::Hide:case QEvent::WindowStateChange:impl_->queue_exclusions();break;default:break; }
    }
    if(watched==qApp && (event->type()==QEvent::ApplicationPaletteChange || event->type()==QEvent::ThemeChange))impl_->palette_changed();
    if(watched==qApp && event->type()==QEvent::ApplicationFontChange)impl_->apply_font(impl_->font_size->value());
    return false;
}
bool Shell::has_snapshot() const { return static_cast<bool>(impl_->snapshot); }
bool Shell::worker_running() const { return impl_->worker.state()!=QProcess::NotRunning; }
QString Shell::status() const { return impl_->status_label->text(); }
QString Shell::document() const { return impl_->reading->document(); }
bool Shell::allow_screenshots(bool enabled) {
    if(!impl_->screenshots->isEnabled())return false;
    impl_->screenshots->setChecked(enabled);return impl_->screenshots->isChecked()==enabled && impl_->apply_capture_policy();
}
bool Shell::screenshots_allowed() const { return impl_->screenshots->isChecked(); }
bool Shell::enable_on_screen_reading(bool enabled) { impl_->on_screen->setChecked(enabled);return impl_->on_screen->isChecked()==enabled; }
bool Shell::qualification_capture_policy() const {
    const auto& p=*impl_;const DWORD wanted=p.screenshots->isChecked() && !p.active && !p.outgoing?WDA_NONE:WDA_EXCLUDEFROMCAPTURE;
    const auto matches=[&](HWND window) { DWORD affinity{};return GetWindowDisplayAffinity(window,&affinity) && affinity==wanted; };
    if(!matches(reinterpret_cast<HWND>(p.controls->winId())) || !matches(reinterpret_cast<HWND>(p.options->winId())) || !matches(reinterpret_cast<HWND>(p.reading->handle())))return false;
    for(const auto& canvas:p.canvases)if(!matches(reinterpret_cast<HWND>(canvas->winId())))return false;
    return true;
}
bool Shell::accessible_contract() const {
    const auto& p=*impl_;auto* button=QAccessible::queryAccessibleInterface(p.refresh_button);auto* capture=QAccessible::queryAccessibleInterface(p.screenshots);
    return p.reading->contract() && button && button->actionInterface() && !button->text(QAccessible::Name).isEmpty() && capture && capture->actionInterface() &&
        !capture->text(QAccessible::Name).isEmpty() && !p.continuous->isChecked() && !p.continuous->isEnabled() && p.close_button->focusPolicy()!=Qt::NoFocus;
}
void Shell::fixture_worker_stalls(bool enabled,bool chatty) {
    auto& p=*impl_;p.stall_fixture=enabled;p.chatty_fixture=chatty;
    if(p.fixture && p.worker.state()!=QProcess::NotRunning) { p.ready=false;p.stopping=true;p.worker.kill(); }
}
bool Shell::fixture_render(const QString& directory,int point_size) {
    auto& p=*impl_;if(!p.fixture || point_size<12 || point_size>72)return false;
    const auto folder=QDir::cleanPath(QDir(directory).absolutePath());
    if(!folder.startsWith(QStringLiteral("Z:/Projects/OkuRead/local-work-data/"),Qt::CaseInsensitive))return false;
    p.font_size->setValue(point_size);p.apply_font(point_size);p.update_reading();
    if(!p.reading->contract())return false;
    const std::array<std::pair<QWidget*,QString>,2> surfaces{{{p.controls.get(),QStringLiteral("controls")},{p.options.get(),QStringLiteral("options")}}};
    for(const auto& [window,name]:surfaces) {
        window->ensurePolished();window->layout()->activate();const auto* screen=window->screen();if(!screen || window->height()>screen->availableGeometry().height() || window->width()>screen->availableGeometry().width())return false;
        QImage image(window->size(),QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);window->render(&image);
        if(!image.save(folder+QStringLiteral("/generated-%1-%2.png").arg(name).arg(point_size)))return false;
    }
    if(p.snapshot && !p.snapshot->pages.empty()) {
        Canvas canvas;canvas.page=p.snapshot->pages.front();canvas.resize(canvas.page.desktop.width,canvas.page.desktop.height);if(!canvas.prepare())return false;
        QImage image(canvas.size(),QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);canvas.render(&image);
        if(qAlpha(image.pixel(0,0))!=0 || qAlpha(image.pixel(image.width()-1,image.height()-1))!=0)return false;
        if(!image.save(folder+QStringLiteral("/generated-overlay-%1.png").arg(point_size)))return false;
    }
    return true;
}
const Snapshot* Shell::qualification_snapshot() const { return impl_->snapshot?&*impl_->snapshot:nullptr; }
ShellDiagnostics Shell::diagnostics() const { auto result=impl_->measurements;result.worker_deadline_terminations=impl_->worker_deadline.terminations();result.reading=impl_->reading->measurement();const auto presentation=impl_->presentation_state();result.planned_words=presentation.planned_words;result.spatial_words=presentation.spatial_words;result.visible_plate_candidates=presentation.visible_plate_candidates;result.overlay_paint_events=presentation.paint_events;result.cluster_windows=static_cast<unsigned>(impl_->canvases.size());result.masked_monitors=impl_->snapshot?impl_->snapshot->masked_monitors:0;return result; }
std::uint32_t Shell::qualification_worker_pid() const { return static_cast<std::uint32_t>(impl_->worker.processId()); }
void Shell::fixture_faults(FixtureFaults faults) { if(impl_->fixture)impl_->faults=std::move(faults); }
bool Shell::fixture_retry_document() { return impl_->fixture && impl_->update_reading(); }
void Shell::qualification_diagnostics() {
    auto& p=*impl_;if(p.diagnostic_window)return;p.diagnostic_window=reinterpret_cast<HWND>(p.controls->winId());
    p.controls->setWindowTitle(QStringLiteral("OkuRead — snapshot controls — local diagnostics"));
    p.controls->setAccessibleDescription(QStringLiteral("Local testing diagnostics are active. Only this application's numeric window and timing data are observed; no images or recognized text are saved."));
    SetPropW(p.diagnostic_window,L"OkuReadPrototype.Kind",reinterpret_cast<HANDLE>(UINT_PTR(1)));
    SetPropW(reinterpret_cast<HWND>(p.reading->handle()),L"OkuReadPrototype.Kind",reinterpret_cast<HANDLE>(UINT_PTR(2)));
    SetPropW(reinterpret_cast<HWND>(p.options->winId()),L"OkuReadPrototype.Kind",reinterpret_cast<HANDLE>(UINT_PTR(3)));
    p.numeric_state();p.diagnostic_heartbeat.setInterval(250);p.diagnostic_heartbeat.setTimerType(Qt::CoarseTimer);
    QObject::connect(&p.diagnostic_heartbeat,&QTimer::timeout,this,[&p] { SetPropW(p.diagnostic_window,L"OkuReadPrototype.Heartbeat",reinterpret_cast<HANDLE>(UINT_PTR(GetTickCount64())));p.numeric_state(); });p.diagnostic_heartbeat.start();
}
std::vector<LayoutMeasurement> Shell::qualification_layout() const { return impl_->layout_measurements; }
double Shell::qualification_font_preparation_ms() const { return impl_->font_preparation_ms; }
bool Shell::qualification_window_recipe() const {
    const auto& p=*impl_;if(p.fixture || !p.exclusion_ok || !p.hotkeys_ok || !p.session_notifications || !p.desktop_available)return false;
    if(p.canvases.size()>ClusterBudget{}.windows)return false;
    for(const auto& canvas:p.canvases) {
        const auto window=reinterpret_cast<HWND>(canvas->winId());const auto style=GetWindowLongPtrW(window,GWL_EXSTYLE);DWORD affinity{};RECT bounds{};
        const auto required=WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|(p.on_screen->isChecked()?0:WS_EX_TRANSPARENT);
        const DWORD wanted=p.screenshots->isChecked() && !p.active?WDA_NONE:WDA_EXCLUDEFROMCAPTURE;
        if((style&required)!=required || static_cast<bool>(style&WS_EX_TRANSPARENT)==p.on_screen->isChecked() || !GetWindowDisplayAffinity(window,&affinity) || affinity!=wanted || !GetWindowRect(window,&bounds))return false;
        const auto& rect=canvas->page.desktop;if(bounds.left!=rect.x || bounds.top!=rect.y || bounds.right-bounds.left!=rect.width || bounds.bottom-bounds.top!=rect.height)return false;
    }
    return true;
}
std::uintptr_t Shell::qualification_reading_window(bool hidden_native_fixture) {
    if(hidden_native_fixture) {
        if(!impl_->fixture)return 0;
        // Native RichEdit is laid out at construction, with its root hidden.
        // Do not show or activate any HWND during this provider fixture.
        impl_->reading_closed=false;
    } else impl_->show_reading();
    const auto window=reinterpret_cast<HWND>(impl_->reading->handle());
    if(!hidden_native_fixture && (!(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST) || !IsWindowVisible(window)))return 0;
    if(!SetPropW(window,L"OkuReadPrototype.Reading",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()))))return 0;
    return reinterpret_cast<std::uintptr_t>(window);
}
bool Shell::qualification_session_open() const { return impl_->session.state()!=AppState::tray_ready && impl_->session.state()!=AppState::quitting; }
bool Shell::qualification_reading_closed() const { return impl_->reading_closed; }
bool Shell::qualification_request_failed() const { return impl_->session.state()==AppState::unavailable && !impl_->active; }
}
