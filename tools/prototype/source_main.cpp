// Generated source for a separately reserved desktop acceptance run. Never
// captures, reads other apps, sends input or changes Windows settings.
#include <windows.h>
#include "../../src/prototype/isolated_desktop.hpp"
#include <dwmapi.h>
#include <QAccessible>
#include <QApplication>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QRawFont>
#include <QResizeEvent>
#include <QScreen>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>
#include <thread>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include <memory>
#include <string_view>

namespace {
class Source final:public QWidget {
public:
    Source():QWidget(nullptr,Qt::Window|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint) {
        setWindowTitle(QStringLiteral("OkuRead generated source test"));auto* close=new QPushButton(QStringLiteral("Close test"),this);
        setAccessibleName(QStringLiteral("Generated OCR source test"));
        setAccessibleDescription(QStringLiteral("This generated source page has an opaque background. OkuRead's text layer is tested over it. Close test or Escape ends the test."));
        QFont face(QStringLiteral("Segoe UI"));face.setPixelSize(28);
        for(auto& label:labels_) { label=new QLabel(this);label->setFont(face);label->setTextFormat(Qt::PlainText);label->setAutoFillBackground(false);auto palette=label->palette();palette.setColor(QPalette::WindowText,Qt::black);label->setPalette(palette); }
        generation(false);
        close->setAccessibleName(QStringLiteral("Close generated screen test"));close->setObjectName(QStringLiteral("closeSourceTest"));
        auto* layout=new QVBoxLayout(this);layout->addStretch();layout->addWidget(close,0,Qt::AlignHCenter);
        QObject::connect(close,&QPushButton::clicked,qApp,&QApplication::quit);new QShortcut(QKeySequence(Qt::Key_Escape),this,[] { qApp->quit(); });close->setFocus();
    }
    void generation(bool beta) {
        const std::array<QString,5> suffix{QStringLiteral("upper left"),QStringLiteral("upper right"),QStringLiteral("lower left"),QStringLiteral("lower right"),QStringLiteral("beneath controls")};
        for(size_t i=0;i<labels_.size();++i) { const auto text=(beta?QStringLiteral("Beta "):QStringLiteral("Alpha "))+suffix[i];labels_[i]->setText(text);labels_[i]->setAccessibleName(text);labels_[i]->adjustSize(); }
        position_labels();update();
    }
    bool accessible_markers() const {
        for(const auto* label:labels_) { const auto* accessible=QAccessible::queryAccessibleInterface(const_cast<QLabel*>(label));if(!accessible || accessible->text(QAccessible::Name)!=label->text())return false; }
        return true;
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter paint(this);paint.fillRect(rect(),Qt::white);
    }
    void resizeEvent(QResizeEvent* event) override { QWidget::resizeEvent(event);position_labels(); }
private:
    std::array<QLabel*,5> labels_{};
    void position_labels() {
        if(!labels_[0])return;
        labels_[0]->move(18,24);labels_[1]->move(std::max(18,width()-labels_[1]->width()-18),24);
        labels_[2]->move(18,std::max(24,height()-labels_[2]->height()-48));
        labels_[3]->move(std::max(18,width()-labels_[3]->width()-18),std::max(24,height()-labels_[3]->height()-48));
        labels_[4]->move(std::max(18,(width()-labels_[4]->width())/2),std::max(24,(height()-labels_[4]->height())/2));
    }
};
void reply(const char* message) { DWORD n{};WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),message,static_cast<DWORD>(strlen(message)),&n,nullptr); }
void compositor_receipt(const char* message) {
    // A compositor/driver wait cannot block the source window's Close button
    // or its auto-close timer. This thread owns no application GPU allocation.
    std::thread([message] { if(SUCCEEDED(DwmFlush()))reply(message);else reply("COMPOSITOR_FAILED\n"); }).detach();
}
}
int main(int argc,char** argv) {
    const bool offscreen=argc==2 && std::string_view(argv[1])=="--offscreen";
    const bool hidden_native=argc==2 && std::string_view(argv[1])=="--hidden-provider-protocol";
    const bool protocol=hidden_native || (argc==2 && std::string_view(argv[1])=="--offscreen-protocol");
    if(!offscreen && !protocol && (argc!=2 || std::string_view(argv[1])!="--desktop-reserved"))return 77;
    if((offscreen || protocol) && !okuread::prototype::on_isolated_test_desktop())return 77;
    if(offscreen || protocol)qputenv("QT_QPA_PLATFORM",hidden_native?"windows":"offscreen");QApplication app(argc,argv);
    if(offscreen || protocol)QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    QFont face(QStringLiteral("Segoe UI"));face.setPixelSize(28);if(!QRawFont::fromFont(face).supportsCharacter('A'))return 1;
    if(offscreen) {
        Source source;source.resize(960,640);
        QImage image(source.size(),QImage::Format_ARGB32);source.render(&image);auto* close=source.findChild<QPushButton*>();
        const auto* accessible=QAccessible::queryAccessibleInterface(close);
        return image.save(QStringLiteral("generated-desktop-source.png")) && source.accessible_markers() && accessible && !accessible->text(QAccessible::Name).isEmpty()?0:1;
    }
    std::vector<std::unique_ptr<Source>> windows;
    for(auto* screen:QGuiApplication::screens()) {
        auto window=std::make_unique<Source>();window->setGeometry(screen->geometry());
        if(!protocol || hidden_native) {
            if(hidden_native) { window->setAttribute(Qt::WA_DontShowOnScreen);window->setAttribute(Qt::WA_ShowWithoutActivating); }
            const auto hwnd=reinterpret_cast<HWND>(window->winId());
            if(!SetPropW(hwnd,L"OkuReadPrototype.Source",reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(GetCurrentProcessId()))))return 1;
            if(hidden_native) { window->show();if(IsWindowVisible(hwnd))return 1; }else window->showFullScreen();
        }
        windows.push_back(std::move(window));
    }
    if(windows.empty())return 1;
    QTimer::singleShot(30000,&app,&QApplication::quit);
    QTimer::singleShot(200,&app,[] { compositor_receipt("READY\n"); });
    std::thread input([&] {
        char command{};DWORD n{};
        while(ReadFile(GetStdHandle(STD_INPUT_HANDLE),&command,1,&n,nullptr) && n) {
            if(command=='Q')break;
            if(command=='B')QMetaObject::invokeMethod(&app,[&] { for(auto& window:windows)window->generation(true);QTimer::singleShot(100,&app,[] { compositor_receipt("BETA\n"); }); },Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(&app,&QApplication::quit,Qt::QueuedConnection);
    });
    const auto result=app.exec();CancelSynchronousIo(input.native_handle());input.join();return result;
}
