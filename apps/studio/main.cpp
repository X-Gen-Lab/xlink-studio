#include "../../ui/workbench/main_window.hpp"
#include "build_info.hpp"
#include <QApplication>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("X-Gen-Lab");
    app.setApplicationName("XLink Studio");
    app.setApplicationVersion(QString::fromUtf8(studio::build::version));
    return ui::runWorkbench(app);
}
