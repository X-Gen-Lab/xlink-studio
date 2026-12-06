#include "../../ui/workbench/main_window.hpp"
#include "build_info.hpp"
#include <QApplication>
#include <QLocale>
#include <QSettings>
#include <QTranslator>
class StudioTranslation final : public QTranslator {
  public:
    QString translate(const char*, const char* text, const char* hint = nullptr,
                      int n = -1) const override {
        return QTranslator::translate("Studio", text, hint, n);
    }
};
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("X-Gen-Lab");
    app.setApplicationName("XLink Studio");
    app.setApplicationVersion(QString::fromUtf8(studio::build::version));
    StudioTranslation translation;
    auto locale = QSettings("X-Gen-Lab", "XLink Studio")
                      .value("appearance/language", QLocale::system().name())
                      .toString();
    if (locale.startsWith("zh") && translation.load(":/i18n/studio_zh_CN.qm"))
        app.installTranslator(&translation);
    return ui::runWorkbench(app);
}
