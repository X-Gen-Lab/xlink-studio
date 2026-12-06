#include "main_window.hpp"
#include "../application/capabilities.hpp"
#include "../application/connection.hpp"
#include "window.hpp"
namespace ui {
void MainWindow::clear_charts() {
    for (auto* chart : pinned_)
        delete chart;
    pinned_.clear();
    scope_->clear();
}
void MainWindow::bind_chart(Scope* chart) {
    chart->onCursor = [this](uint64_t t) { context_.seek(t); };
    chart->onTrigger = [this] { freeze_->setChecked(true); };
    auto selected = signal_->currentData().toList();
    if (selected.size() == 3)
        chart->select(selected[0].toUInt(), selected[1].toUInt(),
                      selected[2].toString().toStdString(), &signal_store_);
    else
        chart->select(0, 0, {});
}
Path MainWindow::path(QString s) {
    return QFileInfo(s).filesystemFilePath();
}
QTreeWidget* MainWindow::tree(QStringList headings) {
    auto t = new QTreeWidget;
    t->setHeaderLabels(headings);
    t->setAlternatingRowColors(true);
    t->setRootIsDecorated(false);
    return t;
}
QVBoxLayout* MainWindow::page(QString id, QString title) {
    auto w = new QWidget;
    auto box = new QVBoxLayout(w);
    box->setContentsMargins(20, 16, 20, 16);
    box->setSpacing(10);
    auto label = new QLabel(title);
    label->setProperty("heading", true);
    box->addWidget(label);
    workbench_.add(id, w);
    return box;
}
void MainWindow::projection(const Deployment& d) {
    context_.bind(qs(content_digest(d.document)), qs(current_input_));
    signal_store_.clear();
    viewed_ = d;
    filter_->project(&viewed_);
    workbench_.project(d);
    network_inspector_->setProject(d);
    network_tabs_->setTabEnabled(0, bool(d.network));
    network_tabs_->setCurrentIndex(d.network ? 0 : 1);
    project_label_->setText(qs(d.revision));
    network_->clear();
    topology_->clear();
    for (const auto& device : d.devices) {
        auto* device_item = new QTreeWidgetItem(
            topology_, {device.name.empty() ? "物理设备待关联" : qs(device.name),
                        device.uid.empty() ? "UID 未提供" : qs(device.uid)});
        for (const auto& runtime : device.runtimes) {
            auto* runtime_item = new QTreeWidgetItem(
                device_item, {runtime.name.empty() ? "执行域未知" : qs(runtime.name), "Runtime"});
            for (const auto& node : runtime.nodes) {
                auto* node_item = new QTreeWidgetItem(
                    runtime_item, {QString("Node %1 / %2").arg(node.domain).arg(node.id),
                                   node.generation ? QString("部署代次 %1").arg(node.generation)
                                                   : QString("部署代次未知")});
                for (auto endpoint : node.endpoints)
                    new QTreeWidgetItem(node_item, {QString("Endpoint %1").arg(endpoint)});
            }
        }
    }
    topology_->expandToDepth(2);
    device_->clear();
    device_rows_.clear();
    signal_->clear();
    for (auto& binding : d.bindings) {
        const auto& f = d.flow(binding.flow);
        const Schema* s = d.schema(f);
        auto row = new QTreeWidgetItem(
            network_, {qs(d.link(binding.interface).name) + QString(" / %1").arg(binding.interface),
                       QString::number(f.id), qs(binding.mode),
                       QString("%1:%2 → %3:%4")
                           .arg(f.source.domain)
                           .arg(f.source.node)
                           .arg(f.destination.domain)
                           .arg(f.destination.node),
                       s ? qs(s->name) : "未知"});
        row->setToolTip(0, "身份来源：部署清单");
        if (s)
            for (auto& field : s->fields) {
                QString key = QString::number(f.id) + " / " + qs(field.name);
                if (!d.legacy_input)
                    key.prepend(QString("%1 / ").arg(binding.interface));
                signal_->addItem(key, QVariantList{binding.interface, f.id, qs(field.name)});
            }
    }
    clear_charts();
    bind_chart(scope_);

    for (int i = 0; i < network_->columnCount(); i++)
        network_->resizeColumnToContents(i);
}
void MainWindow::launch(std::string source, Deployment d, Simulation sim, uint64_t seek,
                        std::optional<InterfaceId> binding) {
    IngressIdentity ingress;
    if (source != "virtual" && source != "replay" && !d.legacy_input) {
        auto id = binding.value_or(d.interfaces.front().id);
        if (!binding && d.interfaces.size() > 1) {
            QStringList choices;
            for (auto& iface : d.interfaces)
                choices << QString("%1 / %2").arg(iface.id).arg(qs(d.link(iface.id).name));
            bool ok{};
            auto selected =
                QInputDialog::getItem(this, "选择部署接口", qs(source), choices, 0, false, &ok);
            if (!ok)
                return;
            id = d.interfaces.at(choices.indexOf(selected)).id;
        }
        ingress = d.ingress(id);
    }
    auto dest = source == "replay" ? Path{} : sessions_->pendingCapture();
    auto previous = runner_;
    const bool replacing = source == "replay" && source_ == "replay" && viewed_archive_ == replay_;
    auto started = sessions_->startInput(d, source, replay_, dest, sim, seek, ingress);
    if (replacing)
        previous->requestStop();
    auto view = sessions_->input(started.first);
    if (view)
        showInput(*view);
}
void MainWindow::showInput(const InputView& view) {
    releaseRaw();
    setInputMode(false);
    runner_ = view.worker;
    current_input_ = view.id;
    source_ = view.source;
    viewed_archive_ = view.archive;
    replay_ = source_ == "replay" ? view.archive : Path{};
    traffic_.clear();
    last_omitted_ = driver_gaps_ = protocol_gaps_ = 0;
    fields_->clear();
    bytes_->clear();
    selected_ = nullptr;
    requested_.reset();
    projection(*view.deployment);
    connection_->setText(qs(source_ + " / " + view.deployment->link_label()));
    status_->setText(tr("Running"));
}
void MainWindow::start_sim() {
    Simulation sim;
    sim.count = count_->value();
    sim.seed = seed_->value();
    sim.fault = fault_->currentText().toStdString();
    launch("virtual", project_, sim);
}
void MainWindow::open_replay() {
    auto folder = QFileDialog::getExistingDirectory(this, "打开采集会话");
    if (folder.isEmpty())
        return;
    replay_ = path(folder);
    Replay test(replay_);
    launch("replay", test.deployment());
    workbench_.open("replay");
}
void MainWindow::show_bytes(uint64_t id, int start, int length) {
    requested_.reset();
    if (auto* frame = traffic_.frame(id)) {
        renderBytes(*frame, start, length);
        return;
    }
    if (viewed_archive_.empty()) {
        bytes_->setPlainText(tr("Record has left the live cache. No archive was configured."));
        return;
    }
    requested_ = Lookup{id, start, length, context_.session(), viewed_archive_};
    bytes_->setPlainText(tr("Reading capture…"));
    pollLookup();
}
void MainWindow::pollLookup() {
    if (reading_ && lookup_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto old = *reading_;
        reading_.reset();
        try {
            auto frame = lookup_.get();
            if (requested_ && requested_->record == old.record &&
                requested_->session == old.session && context_.session() == old.session) {
                auto display = *requested_;
                requested_.reset();
                if (frame)
                    renderBytes(*frame, display.start, display.length);
                else
                    bytes_->setPlainText(tr("Record unavailable in archive"));
            }
        } catch (const std::exception& e) {
            if (requested_ && requested_->session == old.session &&
                requested_->record == old.record) {
                requested_.reset();
                bytes_->setPlainText(QString::fromUtf8(e.what()));
            }
        }
    }
    if (!reading_ && requested_) {
        reading_ = requested_;
        lookup_ = std::async(std::launch::async,
                             [r = *reading_] { return archive_frame(r.file, r.record); });
    }
}
void MainWindow::renderBytes(const Frame& frame, int start, int length) {
    const auto* f = &frame;
    auto id = f->id;
    QString html =
        "<p>记录 " + QString::number(id) + " · CAN " + QString::number(f->can, 16) + "</p><pre>";
    auto bytes = f->bytes();
    for (int i = 0; i < int(std::min<size_t>(bytes.size(), 4096)); i++) {
        auto s = QString("%1 ").arg(bytes[i], 2, 16, QChar('0')).toUpper();
        html +=
            (i >= start && i < start + length ? "<b style='background:#baeada'>" + s + "</b>" : s);
    }
    bytes_->setHtml(html + "</pre>");
}
void MainWindow::select(int row) {
    if (row < 0 || row >= traffic_.rowCount())
        return;
    auto& o = traffic_.at(row);
    selected_ = o.json();
    std::optional<NodeIdentity> node;
    if (o.detail.contains("domain") && o.detail.contains("source_node") &&
        o.detail.contains("source_generation"))
        node = NodeIdentity{o.detail.at("domain").get<uint16_t>(),
                            o.detail.at("source_node").get<uint16_t>(),
                            o.detail.at("source_generation").get<uint64_t>()};
    context_.select("record", QString::number(o.raw.id), node, RecordRef{o.raw.id, o.raw.ingress});
    context_.seek(o.raw.us);
    workbench_.inspect(tr("Record %1").arg(o.raw.id), tr("Observed"), qs(selected_.dump(2)));
    fields_->clear();
    show_bytes(o.raw.id);
    for (auto& [k, v] : o.detail.items()) {
        if (k == "fields" || k == "source_records")
            continue;
        new QTreeWidgetItem(fields_, {qs(k), qs(v.dump())});
    }
    for (auto& f : o.detail.value("fields", Json::array())) {
        auto item = new QTreeWidgetItem(
            fields_,
            {qs(f.at("name")), qs(f.at("value").dump() + " " + f.at("unit").get<std::string>())});
        for (auto& ref : f.at("bytes")) {
            auto child = new QTreeWidgetItem(
                item, {QString("原始记录 %1").arg(ref.at("record").get<uint64_t>()),
                       QString("字节 %1").arg(ref.at("offset").get<int>())});
            auto link = qs(ref.dump());
            child->setData(0, Qt::UserRole, link);
            if (!item->data(0, Qt::UserRole).isValid())
                item->setData(0, Qt::UserRole, link);
        }
    }
    for (auto id : o.detail.value("source_records", Json::array())) {
        auto item = new QTreeWidgetItem(fields_, {"组成帧", qs(id.dump())});
        item->setData(0, Qt::UserRole,
                      qs(Json{{"record", id}, {"offset", 0}, {"length", 0}}.dump()));
    }
}
void MainWindow::drain() {
    if (raw_closing_.valid() &&
        raw_closing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        guard([this] {
            raw_closing_.get();
            if (auto next = std::exchange(pending_connection_, {}))
                applyConnection(*next);
        });
    pollLookup();
    sessions_->poll();
    if (session_list_->isVisible()) {
        auto rows = sessions_->catalog();
        while (session_list_->topLevelItemCount() > int(rows.size()))
            delete session_list_->takeTopLevelItem(session_list_->topLevelItemCount() - 1);
        for (int n = 0; n < int(rows.size()); ++n) {
            auto& r = rows[n];
            auto* item = session_list_->topLevelItem(n);
            if (!item)
                item = new QTreeWidgetItem(session_list_);
            QStringList cells = {qs(r.id),
                                 qs(r.mode),
                                 qs(r.source),
                                 qs(r.state),
                                 QString::number(r.received),
                                 QString::number(r.dropped)};
            for (int c = 0; c < cells.size(); ++c)
                if (item->text(c) != cells[c])
                    item->setText(c, cells[c]);
            item->setToolTip(0, qs(r.revision + " " + r.detail));
        }
    }
    std::deque<Observation> batch;
    std::string note;
    runner_->drain(batch, note);
    if (last_omitted_ != runner_->omitted) {
        signal_store_.gap();
        scope_->gap();
        for (auto* chart : pinned_)
            chart->gap();
        last_omitted_ = runner_->omitted;
    }
    for (auto& o : batch) {
        signal_store_.append(o);
        if (o.raw.flags & Gap)
            driver_gaps_ += o.raw.lost;
        if (o.state == "gap" && !(o.raw.flags & Gap))
            ++protocol_gaps_;
        {
            scope_->append(o);
            for (auto* chart : pinned_)
                chart->append(o);
        }
        if (o.state != "decoded")
            continue;
        auto& j = o.detail;
        for (auto& f : j.at("fields")) {
            std::string key = std::to_string(j.at("flow").get<unsigned>()) + "/" +
                              f.at("name").get<std::string>();
            if (o.raw.ingress.interface)
                key = std::to_string(o.raw.ingress.interface) + " / " + key;
            auto& item = device_rows_[key];
            if (!item)
                item = new QTreeWidgetItem(device_);
            item->setText(0, qs(key));
            item->setText(1, qs(f.at("value").dump() + " " + f.at("unit").get<std::string>()));
            item->setText(2, qs(j.at("source_generation").dump()));
            item->setText(3, QString::number(o.raw.us));
        }
    }
    traffic_.append(batch);
    scope_->update();
    for (auto* chart : pinned_)
        chart->update();
    if (!note.empty()) {
        status_->setText(qs(note));
        workbench_.notify(qs(note));
    }
    counters_->setText(
        tr("RX %1 · Driver gaps %2 · Protocol gaps %3 · UI queue %4 · Cache evictions %5")
            .arg(runner_->seen.load())
            .arg(driver_gaps_)
            .arg(protocol_gaps_)
            .arg(runner_->omitted.load())
            .arg(traffic_.evictions));
}
MainWindow::MainWindow() {
    setWindowTitle("XLink Studio");
    resize(1220, 760);
    buildToolbar();
    buildNetwork();
    buildConsole();
    buildTraffic();
    buildScope();
    buildDevices();
    buildProject();
    buildLab();
    buildSessions();
    buildServices();
    workbench_.freezeHandler([this] { freeze_->toggle(); });
    workbench_.finish();
    projection(project_);
    connect(&timer_, &QTimer::timeout, this, [&] { drain(); });
    timer_.start(33);
}
bool MainWindow::multi_interface_self_test(const Path& project) {
    auto d = Deployment::load(project);
    launch("virtual", d);
    QElapsedTimer t;
    t.start();
    while (runner_->running && t.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    drain();
    if (runner_->running || network_->topLevelItemCount() != 2 || device_rows_.size() != 4)
        return false;
    std::set<InterfaceId> decoded;
    for (int i = 0; i < traffic_.rowCount(); ++i) {
        const auto& row = traffic_.at(i);
        if (row.state == "decoded" && row.evidence.channel)
            decoded.insert(row.evidence.channel->ingress.interface);
    }
    return decoded == std::set<InterfaceId>{10, 20};
}
bool MainWindow::self_test() {
    count_->setValue(2);
    start_sim();
    QElapsedTimer t;
    t.start();
    while (runner_->running && t.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    drain();
    if (traffic_.rowCount() != 2 || device_rows_.size() != 2)
        return false;
    workbench_.open("traffic");
    select(0);
    return selected_["detail"]["fields"][0]["raw"] == -123 &&
           bytes_->toPlainText().contains("85 FF");
}
void MainWindow::closeEvent(QCloseEvent* event) {
    pending_connection_.reset();
    sessions_->stopInputs();
    releaseRaw();
    bool rpc = transactions_->quiesce(), stream = streams_->quiesce();
    setEnabled(false);
    if (sessions_->inputsRunning() || !rpc || !stream || raw_closing_.valid()) {
        event->ignore();
        if (!closing_) {
            closing_ = true;
            QTimer::singleShot(20, this, [this] {
                closing_ = false;
                close();
            });
        }
        return;
    }
    workbench_.save();
    QMainWindow::closeEvent(event);
}
void MainWindow::setInputMode(bool writable) {
    writable_context_ = writable;
    transactions_->setEnabled(writable);
    streams_->setEnabled(writable);
    auto update = [&](QPushButton* button, SendCapability kind) {
        auto capability = CapabilityRegistry::active(kind, writable, raw_session_, sample_flow_,
                                                     publication_.valid());
        button->setEnabled(capability.availability == Availability::Authorized);
        button->setToolTip(tr(capability.reason));
    };
    update(raw_send_, SendCapability::Raw);
    update(publish_, SendCapability::Sample);
}
void MainWindow::releaseRaw() {
    if (!raw_session_)
        return;
    auto id = std::exchange(raw_session_, 0);
    raw_closing_ =
        std::async(std::launch::async, [controller = sessions_, id] { controller->detach(id); });
    raw_send_->setEnabled(false);
    publish_->setEnabled(false);
    sample_flow_.reset();
}
void MainWindow::connectionDialog() {
    auto choice = chooseConnection(this, project_);
    if (!choice)
        return;
    pending_connection_.reset();
    applyConnection(*choice);
}
void MainWindow::applyConnection(const ConnectionChoice& choice) {
    if (choice.mode == "Replay") {
        open_replay();
        return;
    }
    if (choice.mode == "Simulator") {
        start_sim();
        return;
    }
    if (choice.mode.startsWith("Participant")) {
        releaseRaw();
        if (raw_closing_.valid()) {
            pending_connection_ = choice;
            status_->setText(tr("Waiting for the previous connection to drain…"));
            return;
        }
        auto ingress = project_.ingress(choice.interface);
        PortConfig port{choice.source.toStdString(), ingress, PortMode::Participant, choice.node};
        if (choice.sample) {
            raw_session_ = sessions_->attachSample(project_, port, choice.sample);
            sample_flow_ = choice.sample;
        } else
            raw_session_ = sessions_->attachRaw(
                project_, port, {choice.interface, choice.node, choice.can, choice.fd});
        runner_ = std::make_shared<Runner>();
        current_input_ = "participant/" + std::to_string(raw_session_);
        viewed_archive_.clear();
        requested_.reset();
        traffic_.clear();
        fields_->clear();
        bytes_->clear();
        projection(project_);
        raw_interface_ = choice.interface;
        source_ = port.source;
        connection_->setText(tr("Participant · %1").arg(choice.source));
        can_->setText(QString("0x%1").arg(choice.can, 0, 16));
        fd_->setChecked(choice.fd);
        setInputMode(true);
        if (sample_flow_)
            sample_status_->setText(
                tr("Authorized flow %1 · %2").arg(*sample_flow_).arg(choice.source));
        workbench_.open(sample_flow_ ? "publisher" : "console");
        return;
    }
    auto doc = project_.document;
    if (!explicit_project_ || (choice.provider != "socketcan" && choice.provider != "qtcan")) {
        doc["flows"] = Json::array();
        if (doc.at("format") == 2)
            doc["bindings"] = Json::array();
    }
    if (doc.at("format") == 1)
        doc["link"] = choice.source.toStdString();
    launch(choice.source.toStdString(), Deployment::parse(doc), {}, 0, choice.interface);
}
void MainWindow::openProject(const Path& file) {
    pending_connection_.reset();
    auto d = Deployment::load(file);
    Engine valid(d);
    sessions_->stopInputs();
    runner_ = std::make_shared<Runner>();
    current_input_.clear();
    viewed_archive_.clear();
    requested_.reset();
    releaseRaw();
    setInputMode(true);
    sessions_->armCapture({});
    source_.clear();
    replay_.clear();
    project_ = d;
    editor_->load(d);
    transactions_->projectChanged();
    streams_->projectChanged();
    explicit_project_ = true;
    traffic_.clear();
    scope_->clear();
    fields_->clear();
    bytes_->clear();
    projection(d);
    connection_->setText(QObject::tr("Offline"));
    status_->setText(QObject::tr("Deployment loaded"));
}
bool MainWindow::saveNetworkImage(const Path& file, QString dest) {
    openProject(file);
    resize(1440, 900);
    workbench_.open("network");
    drain();
    QApplication::processEvents();
    return grab().save(dest);
}
bool MainWindow::measureInteraction(const Path& file, QString output) {
    openProject(file);
    count_->setValue(4000);
    start_sim();
    QStringList docs{"network", "traffic", "scope", "schema", "replay", "lab", "operations"};
    std::vector<double> elapsed;
    elapsed.reserve(140);
    for (int i = 0; i < 147; ++i) {
        QElapsedTimer sample;
        sample.start();
        workbench_.open(docs[i % docs.size()]);
        QApplication::processEvents();
        centralWidget()->repaint();
        if (i >= 7)
            elapsed.push_back(sample.nsecsElapsed() / 1e6);
    }
    std::sort(elapsed.begin(), elapsed.end());
    auto p95 = elapsed[(95 * elapsed.size() + 99) / 100 - 1];
    Json report = {
        {"origin", "software_measurement"},
        {"scenario", "visible document activation and central repaint during virtual input"},
        {"platform", QGuiApplication::platformName().toStdString()},
        {"samples", elapsed.size()},
        {"p50_ms", elapsed[elapsed.size() / 2]},
        {"p95_ms", p95},
        {"max_ms", elapsed.back()},
        {"observed_input", runner_->seen.load()},
        {"ui_drops", runner_->omitted.load()},
        {"reference_target_ms", 100},
        {"p95_within_target", p95 <= 100}};
    runner_->requestStop();
    QSaveFile out(output);
    auto bytes = QByteArray::fromStdString(report.dump(2));
    return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit();
}
void MainWindow::buildToolbar() {
    auto bar = addToolBar(tr("Session"));
    bar->setObjectName("sessionToolbar");
    bar->setMovable(false);
    auto* brand = new QLabel("XLink Studio");
    brand->setObjectName("brand");
    bar->addWidget(brand);
    project_label_ = new QLabel;
    project_label_->setObjectName("projectLabel");
    bar->addWidget(project_label_);
    bar->addSeparator();
    auto action = [&](QString name, auto fn) {
        auto* a = workbench_.commands.add(name, {}, [this, fn] { guard(fn); });
        bar->addAction(a);
        workbench_.fileMenu()->addAction(a);
    };
    action(QObject::tr("Open project"), [&] {
        auto s =
            QFileDialog::getOpenFileName(this, QObject::tr("Open deployment"), {}, "JSON (*.json)");
        if (s.isEmpty())
            return;
        openProject(path(s));
    });
    action(QObject::tr("New session window"), [&] {
        auto* w = new MainWindow;
        w->setAttribute(Qt::WA_DeleteOnClose);
        w->show();
    });
    action(tr("Connections…"), [this] { connectionDialog(); });
    action(tr("Simulator"), [this] { start_sim(); });
    action(QObject::tr("Record to…"), [&] {
        auto dest =
            QFileDialog::getSaveFileName(this, "下一次连接的采集目录", {}, "XLink 会话 (*.xcap)");
        if (dest.isEmpty())
            return;
        auto capture = path(dest);
        if (std::filesystem::exists(capture)) {
            throw std::runtime_error("请选择新的目录名");
        }
        sessions_->armCapture(capture);
        status_->setText("下一次实时或虚拟连接将记录到 " + dest);
    });
    action(QObject::tr("Open recording"), [&] { open_replay(); });
    action(QObject::tr("Stop"), [&] {
        pending_connection_.reset();
        runner_->requestStop();
        releaseRaw();
        setInputMode(true);
        status_->setText(tr("Stop requested"));
    });
    status_ = new QLabel(QObject::tr("Ready"));
    connection_ = new QLabel(QObject::tr("Offline"));
    counters_ = new QLabel;
    statusBar()->addWidget(connection_);
    statusBar()->addWidget(status_, 1);
    statusBar()->addPermanentWidget(counters_);
}

int runWorkbench(QApplication& app) {
    MainWindow window;
    auto args = app.arguments();
    window.show();
    if (args.size() == 4 && args[1] == "--interaction-profile") {
        try {
            return window.measureInteraction(QFileInfo(args[2]).filesystemFilePath(), args[3]) ? 0
                                                                                               : 1;
        } catch (const std::exception& e) {
            qWarning("%s", e.what());
            return 2;
        }
    }
    if (args.size() == 4 && args[1] == "--network-image") {
        try {
            return window.saveNetworkImage(QFileInfo(args[2]).filesystemFilePath(), args[3]) ? 0
                                                                                             : 1;
        } catch (const std::exception& e) {
            qWarning("%s", e.what());
            return 2;
        }
    }
    if (args.contains("--shell-self-test"))
        return window.shell_test() ? 0 : 1;
    if (args.contains("--self-test"))
        return window.self_test() ? 0 : 1;
    if (args.size() == 3 && args[1] == "--multi-interface-self-test")
        return window.multi_interface_self_test(QFileInfo(args[2]).filesystemFilePath()) ? 0 : 1;
    return app.exec();
}
} // namespace ui