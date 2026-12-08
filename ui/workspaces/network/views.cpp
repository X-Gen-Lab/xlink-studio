#include "../../application/report_query.hpp"
#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildNetwork() {
    auto net = page("network", tr("Network and flows"));
    network_ = tree({QObject::tr("Link"), "Flow", QObject::tr("Binding"),
                     QObject::tr("Source → destination"), "Schema"});
    auto* topology = network_tabs_ = new QTabWidget;
    topology_ = tree({QObject::tr("Declared object"), QObject::tr("Identity source")});
    topology_->setRootIsDecorated(true);
    topology_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    topology->addTab(topology_, tr("Devices and endpoints"));
    topology->addTab(network_, tr("Channel bindings"));
    network_inspector_ = new NetworkInspector;
    network_inspector_->selectNode = [this](NodeIdentity id) {
        auto name = QString("%1 / %2").arg(id.domain).arg(id.node);
        context_.select("node", name, id);
        Json value{{"domain", id.domain}, {"id", id.node}, {"generation", id.generation}};
        for (const auto& device : viewed_.devices)
            for (const auto& runtime : device.runtimes)
                for (const auto& node : runtime.nodes)
                    if (node.domain == id.domain && node.id == id.node &&
                        node.generation == id.generation)
                        value.update(Json{{"device", device.name},
                                          {"runtime", runtime.name},
                                          {"endpoints", node.endpoints}});
        workbench_.inspect(InspectorKind::Node, name, tr("Declared"), value);
    };
    connect(&context_, &WorkspaceContext::selectionChanged, this, [this] {
        auto& selected = context_.selection();
        if (selected && selected->node)
            network_inspector_->highlight(*selected->node);
    });
    topology->insertTab(0, network_inspector_, tr("Topology"));
    auto* mode = new QComboBox;
    mode->setObjectName("topologyOrigin");
    mode->addItems({tr("Declared"), tr("Observed"), tr("Local runtime"), tr("Deployment diff")});
    auto* refresh = new QPushButton(tr("Inspect"));
    auto* tools = new QHBoxLayout;
    tools->addWidget(mode, 1);
    tools->addWidget(refresh);
    net->addLayout(tools);
    auto* panels = new QSplitter(Qt::Vertical);
    panels->addWidget(topology);
    auto* report = new QPlainTextEdit;
    report->setReadOnly(true);
    panels->addWidget(report);
    report->hide();
    net->addWidget(panels);
    auto* reader = new ReportQuery(report);
    reader->display = [this, report](bool ok, QString text) {
        report->setPlainText(text);
        if (ok)
            guard([&] {
                auto result = Json::parse(text.toStdString());
                if (result.at("deployment_digest") == content_digest(viewed_.document))
                    network_inspector_->overlay(result.at("channel_activity"),
                                                qs(result.at("origin")));
            });
    };
    auto inspect = [=, this] {
        int index = mode->currentIndex();
        report->setVisible(index != 0);
        network_inspector_->overlay(Json::array(), {});
        if (viewed_.network)
            topology->setCurrentIndex(0);
        reader->cancel();
        if (index == 0)
            return;
        try {
            if (index == 1) {
                if (browser_.view().archive.empty()) {
                    report->setPlainText(
                        tr("Select a recorded session to inspect channel activity."));
                    return;
                }
                report->setPlainText(tr("Reading capture…"));
                QStringList args{"topology", "--session",
                                 QString::fromStdString(browser_.view().archive.string())};
                if (auto time = context_.time())
                    args << "--through-us" << QString::number(*time);
                reader->run(args);
            } else if (index == 2) {
                network_inspector_->overlay(
                    Json::array(), {}, sessions_->localNodes(content_digest(viewed_.document)));
                QStringList rows;
                for (const auto& session : sessions_->catalog())
                    if (session.revision == content_digest(viewed_.document))
                        rows << QString("%1   %2   %3   %4")
                                    .arg(qs(session.id), qs(session.mode), qs(session.source),
                                         qs(session.state));
                report->setPlainText(
                    rows.isEmpty()
                        ? tr("No local session for this deployment. Remote installation unknown.")
                        : rows.join("\n"));
            } else {
                auto candidate =
                    Deployment::parse(Json::parse(schema_->toPlainText().toStdString()));
                report->setPlainText(qs(compare_networks(viewed_, candidate).dump(2)));
            }
        } catch (const std::exception& e) {
            report->setPlainText(qs(e.what()));
        }
    };
    connect(mode, &QComboBox::currentIndexChanged, this, inspect);
    connect(refresh, &QPushButton::clicked, this, inspect);
    auto invalidate = [=, this] {
        reader->cancel();
        if (mode->currentIndex() == 1) {
            network_inspector_->overlay(Json::array(), {});
            report->setPlainText(tr("Select Inspect for the current session and time."));
        }
    };
    connect(&context_, &WorkspaceContext::scopeChanged, this, invalidate);
    connect(&context_, &WorkspaceContext::timeChanged, this, invalidate);
}

} // namespace ui
