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
        workbench_.inspect(name, tr("Declared"), tr("Node generation %1").arg(id.generation));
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
    auto* panels = new QStackedWidget;
    panels->addWidget(topology);
    auto* report = new QPlainTextEdit;
    report->setReadOnly(true);
    panels->addWidget(report);
    net->addWidget(panels);
    auto* reader = new QProcess(report);
    auto inspect = [=, this] {
        int index = mode->currentIndex();
        panels->setCurrentIndex(index == 0 ? 0 : 1);
        if (reader->state() != QProcess::NotRunning)
            reader->kill();
        if (index == 0)
            return;
        try {
            if (index == 1) {
                if (viewed_archive_.empty()) {
                    report->setPlainText(
                        tr("Select a recorded session to inspect channel activity."));
                    return;
                }
                report->setPlainText(tr("Reading capture…"));
                reader->setProperty("session", context_.session());
                auto cli = QCoreApplication::applicationDirPath() + "/xlink-cli";
#ifdef Q_OS_WIN
                cli += ".exe";
#endif
                if (reader->state() != QProcess::NotRunning) {
                    report->setPlainText(
                        tr("Previous query is closing. Select Inspect to refresh."));
                    return;
                }
                QStringList args{"topology", "--session",
                                 QString::fromStdString(viewed_archive_.string())};
                if (auto time = context_.time())
                    args << "--through-us" << QString::number(*time);
                reader->start(cli, args);
            } else if (index == 2) {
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
    connect(reader, &QProcess::finished, this, [=, this](int code, QProcess::ExitStatus) {
        if (mode->currentIndex() == 1 &&
            reader->property("session").toString() == context_.session())
            report->setPlainText(QString::fromUtf8(code ? reader->readAllStandardError()
                                                        : reader->readAllStandardOutput()));
    });
    connect(reader, &QProcess::errorOccurred, this, [=] {
        if (mode->currentIndex() == 1)
            report->setPlainText(reader->errorString());
    });
    connect(mode, &QComboBox::currentIndexChanged, this, inspect);
    connect(refresh, &QPushButton::clicked, this, inspect);
    connect(&context_, &WorkspaceContext::selectionChanged, this, [=, this] {
        if (mode->currentIndex() == 1 &&
            reader->property("session").toString() != context_.session())
            report->setPlainText(tr("Select Inspect for the current session."));
    });
}

} // namespace ui
