#include "../ui/workbench/documents.hpp"
#include "../ui/workspaces/monitor/session_document.hpp"
#include <QApplication>
#include <QElapsedTimer>

using namespace studio;
namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        SessionCatalog catalog;
        auto d = Deployment::example();
        Simulation sim;
        sim.count = 50000;
        sim.period_us = 1000;
        auto a = catalog.startInput(d, "virtual", {}, {}, sim, 0, {});
        auto b = catalog.startInput(d, "virtual", {}, {}, sim, 0, {});
        ui::Documents docs;
        docs.add("home", "Home", new QWidget);
        docs.open("home");
        auto add = [&](const std::string& id, ui::MonitorDocument type) {
            auto input = catalog.input(id).value();
            auto key = QString::fromStdString(id) +
                       (type == ui::MonitorDocument::Scope ? "/scope" : "/traffic");
            docs.openScoped(key, key, [=] { return new ui::SessionDocument(input, type); });
        };
        add(a.first, ui::MonitorDocument::Traffic);
        docs.split(Qt::Horizontal);
        add(b.first, ui::MonitorDocument::Traffic);
        add(a.first, ui::MonitorDocument::Scope);
        add(b.first, ui::MonitorDocument::Scope);
        add(a.first, ui::MonitorDocument::Traffic);
        auto tables = docs.findChildren<QTableView*>();
        auto freezes = docs.findChildren<QCheckBox*>();
        require(tables.size() == 2 && freezes.size() == 2, "one document per scoped key");
        QElapsedTimer deadline;
        deadline.start();
        while ((!tables[0]->model()->rowCount() || !tables[1]->model()->rowCount()) &&
               deadline.elapsed() < 2000) {
            app.processEvents();
            QThread::msleep(2);
        }
        require(tables[0]->model() != tables[1]->model() && tables[0]->model()->rowCount() &&
                    tables[1]->model()->rowCount(),
                "independent traffic models");
        freezes[0]->setChecked(true);
        require(!freezes[1]->isChecked(), "freeze leaked across sessions");
        require(!QJsonDocument(docs.layoutState()).toJson().contains("input/"),
                "session persisted in layout");
        docs.closeScoped();
        require(a.second->running && b.second->running, "closing a document stopped a worker");
        catalog.stopInputs();
        return 0;
    } catch (const std::exception& e) {
        qWarning("%s", e.what());
        return 1;
    }
}
