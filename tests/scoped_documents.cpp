#include "../ui/workbench/documents.hpp"
#include "../ui/workbench/inspector.hpp"
#include "../ui/workspaces/monitor/session_document.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <set>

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
        ui::Inspector inspector;
        std::set<std::string> inspected;
        auto* properties = inspector.findChild<QTreeWidget*>("inspectorProperties");
        auto field = [properties](const char* key) {
            auto rows = properties->findItems(key, Qt::MatchExactly);
            return rows.size() == 1 ? rows.front()->text(1) : QString{};
        };
        docs.add("home", "Home", new QWidget);
        docs.open("home");
        auto add = [&](const std::string& id, ui::MonitorDocument type) {
            auto input = catalog.input(id).value();
            auto key = QString::fromStdString(id) +
                       (type == ui::MonitorDocument::Scope ? "/scope" : "/traffic");
            docs.openScoped(key, key, [&, input, type] {
                auto* doc = new ui::SessionDocument(input, type);
                doc->inspectRecord = [&](const Json& row) {
                    inspected.insert(row.at("session").get<std::string>());
                    inspector.showValue(ui::InspectorKind::Record, "Record", "Observed", row);
                };
                return doc;
            });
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
        for (auto* table : tables)
            table->setCurrentIndex(table->model()->index(0, 0));
        require(inspected == std::set<std::string>{a.first, b.first} &&
                    !field("Record").isEmpty() && !field("Deployment fingerprint").isEmpty(),
                "scoped record inspector identity");
        inspector.showValue(ui::InspectorKind::Node, "node", "Declared",
                            {{"domain", 2}, {"id", 20}, {"generation", 7}});
        require(field("Generation") == "7" && field("Remote state") == "Unknown" &&
                    field("Session").isEmpty(),
                "declaration should only establish node identity");
        inspector.showValue(ui::InspectorKind::Operation, "RPC", "Operation history",
                            {{"id", 4}, {"state", "timeout"}, {"remote", "unknown"}});
        require(field("Local state") == "timeout" && field("Remote result") == "unknown",
                "local timeout and remote outcome must remain independent");
        inspector.showValue(ui::InspectorKind::Flow, "flow", "Declared",
                            {{"id", 4}, {"requires", {"trusted-link"}}});
        require(field("Flow") == "4" && field("Protection requirements").contains("trusted-link"),
                "declared flow contract");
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
