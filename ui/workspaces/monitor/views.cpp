#include "../../application/report_query.hpp"
#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildTraffic() {
    auto overview = page("overview", tr("Communication overview"));
    auto* metrics = new QTreeWidget;
    metrics->setHeaderLabels({tr("Metric"), tr("Value"), tr("Evidence")});
    QStringList labels{
        tr("RX records / s"), tr("Local TX or echo / s"),    tr("Driver loss"), tr("Protocol gaps"),
        tr("UI queue drops"), tr("Display cache evictions"), tr("Recorder"),    tr("Bus load")};
    QStringList origins{tr("Input provider"),     tr("Input provider"),
                        tr("Driver gap records"), tr("Protocol observations"),
                        tr("Display subscriber"), tr("Traffic cache"),
                        tr("Recording session"),  tr("No measured utilization")};
    for (int i = 0; i < labels.size(); ++i)
        new QTreeWidgetItem(metrics, {labels[i], tr("Unknown"), origins[i]});
    metrics->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    overview->addWidget(metrics);
    auto* timer = new QTimer(metrics);
    connect(
        timer, &QTimer::timeout, this,
        [this, metrics, last = QString(), rx = uint64_t{}, tx = uint64_t{},
         stamp = std::chrono::steady_clock::now()]() mutable {
            auto now = std::chrono::steady_clock::now();
            auto seconds = std::chrono::duration<double>(now - stamp).count();
            auto r = browser_.view().worker->rx.load(), t = browser_.view().worker->local.load();
            auto value = [&](int i, QString v) { metrics->topLevelItem(i)->setText(1, v); };
            bool comparable =
                last == context_.session() && !last.isEmpty() && seconds > 0 && r >= rx && t >= tx;
            value(0, comparable ? QString::number((r - rx) / seconds, 'f', 1) : tr("Unknown"));
            value(1, comparable ? QString::number((t - tx) / seconds, 'f', 1) : tr("Unknown"));
            value(2, QString::number(browser_.view().worker->driver_loss.load()));
            value(3, QString::number(browser_.view().worker->protocol_gaps.load()));
            value(4, QString::number(browser_.view().worker->omitted.load()));
            value(5, QString::number(traffic_.evictions));
            value(6, browser_.view().source == "replay" ? tr("Replay")
                     : browser_.view().archive.empty()  ? tr("Off")
                     : browser_.view().worker->failed   ? tr("Faulted")
                     : browser_.view().worker->running  ? tr("Recording")
                                                        : tr("Stopped"));
            QStringList estimates;
            for (const auto& link : browser_.view().worker->linkReport())
                if (link.at("modeled_load_percent").is_number())
                    estimates << QString("%1 · %2%")
                                     .arg(link.at("interface").get<unsigned>())
                                     .arg(link.at("modeled_load_percent").get<double>(), 0, 'f', 1);
            value(7, estimates.isEmpty() ? tr("Unknown") : estimates.join(", "));
            metrics->topLevelItem(7)->setText(
                2, estimates.isEmpty() ? tr("No measured utilization")
                                       : tr("Observed traffic × declared frame cost"));
            last = context_.session();
            rx = r;
            tx = t;
            stamp = now;
        });
    timer->start(1000);
    auto* diagnostics = new QTreeWidget;
    diagnostics->setHeaderLabels({tr("Diagnostic"), tr("Observation"), tr("Session evidence")});
    auto* reports = new ReportQuery(diagnostics);
    auto live = std::make_shared<std::optional<Json>>();
    reports->display = [this, diagnostics, live](bool ok, QString text) {
        guard([&] {
            if (!ok)
                throw std::runtime_error(text.toStdString());
            auto result = Json::parse(text.toStdString());
            if (*live) {
                auto comparison = compare_diagnostics(**live, result);
                result = **live;
                result["comparison"] = std::move(comparison);
            }
            diagnostics->clear();
            for (const char* name : {"links", "flows", "timeline", "comparison"}) {
                if (!result.contains(name))
                    continue;
                auto* group = new QTreeWidgetItem(diagnostics, {tr(name)});
                const auto& entries = result.at(name);
                if (!entries.is_array()) {
                    new QTreeWidgetItem(group, {tr("Compared captures"), qs(entries.dump())});
                    continue;
                }
                for (const auto& row : entries) {
                    auto* item =
                        new QTreeWidgetItem(group, {qs(row.value("state", std::string(name))),
                                                    qs(row.dump()), qs(result.at("source"))});
                    item->setToolTip(1, qs(row.dump(2)));
                    if (row.contains("record"))
                        item->setData(
                            0, Qt::UserRole,
                            QVariant::fromValue(qulonglong(row.at("record").get<uint64_t>())));
                }
            }
        });
    };
    auto queryDiagnostics = [this, reports, live](bool compare) {
        const auto& input = browser_.view();
        if (!input.deployment)
            throw std::runtime_error("Select an input session.");
        QStringList args{"analyze", "--session"};
        live->reset();
        if (compare) {
            auto revision = context_.revision();
            auto reference = QFileDialog::getExistingDirectory(this, tr("Reference recording"));
            if (reference.isEmpty() || revision != context_.revision())
                return;
            if (input.source != "replay") {
                uint64_t cursor{};
                auto batch = input.worker->read(cursor, 2048);
                *live = Json{{"source", "retained input observations"},
                             {"capture_session", input.id},
                             {"older_observations", batch.missed},
                             {"links", input.worker->linkReport()},
                             {"deployment_digest", content_digest(input.deployment->document)},
                             {"flows", observed_flow_intervals(batch.rows, *input.deployment)}};
                args << reference;
            } else
                args << qs(input.archive.string()) << "--compare" << reference;
        } else {
            if (input.archive.empty())
                throw std::runtime_error("Select an input with a capture archive.");
            args << qs(input.archive.string());
        }
        reports->run(args);
    };
    auto* actions = new QHBoxLayout;
    actions->addWidget(
        button(tr("Analyze recording"), [queryDiagnostics] { queryDiagnostics(false); }));
    actions->addWidget(
        button(tr("Compare recording…"), [queryDiagnostics] { queryDiagnostics(true); }));
    overview->addLayout(actions);
    overview->addWidget(diagnostics);
    connect(&context_, &WorkspaceContext::scopeChanged, diagnostics, [=] {
        reports->cancel();
        diagnostics->clear();
    });
    connect(diagnostics, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        if (auto id = item->data(0, Qt::UserRole); id.isValid()) {
            workbench_.open("traffic");
            show_bytes(id.toULongLong());
        }
    });
    auto ins = page("traffic", tr("Protocol analyzer"));
    auto split = new QSplitter(Qt::Vertical);
    table_ = new QTableView;
    auto filter = new QLineEdit;
    filter->setObjectName("documentSearch");
    filter->setPlaceholderText(tr("domain == 1 && node == 20"));
    auto* queryBar = new QHBoxLayout;
    queryBar->addWidget(filter, 1);
    auto* useNode = new QPushButton(tr("Filter selected node"));
    useNode->setEnabled(false);
    queryBar->addWidget(useNode);
    ins->addLayout(queryBar);
    connect(&context_, &WorkspaceContext::selectionChanged, this, [this, useNode] {
        useNode->setEnabled(context_.selection() && context_.selection()->node.has_value());
    });
    connect(useNode, &QPushButton::clicked, this, [this, filter] {
        if (auto& ref = context_.selection(); ref && ref->node) {
            auto n = *ref->node;
            filter->setText(
                QString("identity == \"%1/%2/%3\"").arg(n.domain).arg(n.node).arg(n.generation));
        }
    });
    auto* proxy = filter_ = new TrafficFilter(traffic_, table_);
    proxy->setSourceModel(&traffic_);
    table_->setModel(proxy);
    auto* error = new QLabel;
    error->hide();
    ins->addWidget(error);
    connect(filter, &QLineEdit::textChanged, this, [this, error](const QString& text) {
        try {
            filter_->expression(text.toStdString());
            error->hide();
        } catch (const std::exception& e) {
            error->setText(tr("Previous filter retained · %1").arg(QString::fromUtf8(e.what())));
            error->show();
        }
    });
    QSettings prefs("X-Gen-Lab", "XLink Studio");
    traffic_.capacity(prefs.value("monitor/rows", 20000).toInt());
    workbench_.fileMenu()->addAction(
        workbench_.commands.add(tr("Traffic cache capacity…"), {}, [this] {
            bool ok;
            auto n = QInputDialog::getInt(this, tr("Traffic cache"), tr("Maximum visible records"),
                                          traffic_.limit, 10000, 50000, 1000, &ok);
            if (ok) {
                traffic_.capacity(n);
                QSettings("X-Gen-Lab", "XLink Studio").setValue("monitor/rows", n);
            }
        }));
    ins->addWidget(button(tr("Find raw record…"), [this] {
        bool ok;
        auto text = QInputDialog::getText(this, tr("Raw evidence"), tr("Record number"),
                                          QLineEdit::Normal, {}, &ok);
        bool valid = false;
        auto id = text.toULongLong(&valid);
        if (ok && valid && id)
            show_bytes(id);
    }));
    ins->addWidget(button(tr("Query archive…"), [this, filter] {
        if (browser_.view().archive.empty())
            throw std::invalid_argument("Select a recorded session first");
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Archive query"));
        dialog.resize(700, 460);
        QVBoxLayout layout(&dialog);
        QLineEdit expr(filter->text());
        QPushButton search(tr("Search")), next(tr("Next page"));
        QTreeWidget rows;
        QLabel status;
        rows.setHeaderLabels({tr("Record"), tr("Time (µs)"), tr("Interface"), tr("State")});
        layout.addWidget(&expr);
        layout.addWidget(&search);
        layout.addWidget(&rows);
        layout.addWidget(&status);
        layout.addWidget(&next);
        next.setEnabled(false);
        QProcess worker;
        auto dir = browser_.view().archive;
        auto revision = context_.revision();
        uint64_t after = 0, record = 0;
        QString query;
        auto run = [&] {
            QString exe = QCoreApplication::applicationDirPath() + "/xlink-cli";
#ifdef Q_OS_WIN
            exe += ".exe";
#endif
            search.setEnabled(false);
            next.setEnabled(false);
            rows.clear();
            status.setText(tr("Reading capture…"));
            worker.start(exe,
                         {"query", "--session", QString::fromStdString(dir.string()), "--where",
                          query, "--after", QString::number(after), "--limit", "100"});
        };
        connect(&search, &QPushButton::clicked, &dialog, [&] {
            after = 0;
            query = expr.text();
            run();
        });
        connect(&next, &QPushButton::clicked, &dialog, run);
        connect(&worker, &QProcess::errorOccurred, &dialog, [&] {
            status.setText(worker.errorString());
            search.setEnabled(true);
        });
        connect(&worker, &QProcess::finished, &dialog, [&](int code, QProcess::ExitStatus) {
            search.setEnabled(true);
            if (code) {
                status.setText(QString::fromUtf8(worker.readAllStandardError()));
                return;
            }
            try {
                auto page = Json::parse(worker.readAllStandardOutput().toStdString());
                after = page.at("after");
                next.setEnabled(page.at("more").get<bool>());
                for (auto& r : page.at("rows"))
                    new QTreeWidgetItem(&rows, {qs(r["record"].dump()), qs(r["time_us"].dump()),
                                                qs(r["interface"].dump()), qs(r["state"])});
                status.setText(
                    tr("%1 matching records on this page").arg(rows.topLevelItemCount()));
            } catch (const std::exception& e) {
                status.setText(qs(e.what()));
            }
        });
        connect(&rows, &QTreeWidget::itemActivated, &dialog, [&](QTreeWidgetItem* item) {
            record = item->text(0).toULongLong();
            dialog.accept();
        });
        query = expr.text();
        run();
        dialog.exec();
        if (worker.state() != QProcess::NotRunning)
            worker.kill();
        if (record && context_.revision() == revision && dir == browser_.view().archive)
            show_bytes(record);
    }));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->horizontalHeader()->setStretchLastSection(true);
    split->addWidget(table_);
    auto bottom = new QSplitter;
    fields_ = tree({QObject::tr("Field"), QObject::tr("Value")});
    fields_->setRootIsDecorated(true);
    bottom->addWidget(fields_);
    bytes_ = new QTextBrowser;
    bottom->addWidget(bytes_);
    split->addWidget(bottom);
    ins->addWidget(split);
    connect(table_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this, proxy](auto i, auto) { select(proxy->mapToSource(i).row()); });
    connect(fields_, &QTreeWidget::itemClicked, this, [&](auto item, int) {
        auto link = item->data(0, Qt::UserRole);
        if (link.isValid()) {
            auto r = Json::parse(link.toString().toStdString());
            show_bytes(r["record"], r["offset"], r["length"]);
        }
    });
}

void MainWindow::buildScope() {
    auto sc = page("scope", tr("Signals and scope"));
    signal_ = new QComboBox;
    freeze_ = new QCheckBox(QObject::tr("Freeze display"));
    auto controls = new QHBoxLayout;
    controls->addWidget(signal_, 1);
    controls->addWidget(freeze_);
    auto pane = new QWidget;
    charts_ = new QGridLayout(pane);
    scope_ = new Scope;
    scope_->setMinimumHeight(200);
    charts_->addWidget(scope_, 0, 0);
    connect(freeze_, &QCheckBox::toggled, this, [this](bool hold) {
        scope_->freeze(hold);
        for (auto* c : pinned_)
            c->freeze(hold);
    });
    connect(&context_, &WorkspaceContext::timeChanged, this, [this] {
        auto t = context_.time().value_or(0);
        scope_->setCursor(t);
        for (auto* c : pinned_)
            c->setCursor(t);
    });
    controls->addWidget(button(tr("Compare…"), [this] {
        QStringList names{tr("No comparison")};
        for (int i = 0; i < signal_->count(); ++i)
            names << signal_->itemText(i);
        bool ok = false;
        auto choice = QInputDialog::getItem(this, tr("Overlay signal"),
                                            tr("Independent right axis"), names, 0, false, &ok);
        if (!ok)
            return;
        auto i = names.indexOf(choice) - 1;
        if (i < 0) {
            scope_->compare({});
            return;
        }
        auto v = signal_->itemData(i).toList();
        if (v.size() == 3)
            scope_->compare(
                SignalKey{uint16_t(v[0].toUInt()), v[1].toUInt(), v[2].toString().toStdString()});
    }));
    controls->addWidget(button(tr("Trigger…"), [this] {
        bool ok = false;
        auto level =
            QInputDialog::getDouble(this, tr("Rising-edge trigger"),
                                    tr("Threshold in signal units"), 0, -1e15, 1e15, 6, &ok);
        if (ok) {
            scope_->setTrigger(level);
            freeze_->setChecked(false);
        }
    }));
    controls->addWidget(button(tr("Export CSV…"), [this] {
        auto file = QFileDialog::getSaveFileName(this, tr("Scope samples"), {}, "CSV (*.csv)");
        if (file.isEmpty())
            return;
        QSaveFile out(file);
        if (!out.open(QIODevice::WriteOnly))
            throw std::runtime_error("Cannot open CSV");
        QTextStream csv(&out);
        scope_->exportCsv(csv);
        csv.flush();
        if (csv.status() != QTextStream::Ok || !out.commit())
            throw std::runtime_error("Cannot save CSV");
    }));
    controls->addWidget(button(QObject::tr("Pin signal"), [&] {
        if (signal_->currentIndex() < 0 || pinned_.size() >= 31)
            return;
        auto* chart = new Scope;
        bind_chart(chart);
        chart->setMinimumHeight(185);
        auto n = pinned_.size() + 1;
        charts_->addWidget(chart, int(n / 2), int(n % 2));
        pinned_.push_back(chart);
    }));
    controls->addWidget(button(QObject::tr("Remove pinned signals"), [&] { clear_charts(); }));
    sc->addLayout(controls);
    auto scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(pane);
    sc->addWidget(scroll, 1);
    connect(signal_, &QComboBox::currentIndexChanged, this, [&](int) { bind_chart(scope_); });
}

void MainWindow::buildDevices() {
    auto dev = page("devices", tr("Devices"));
    device_ = tree({QObject::tr("Schema / flow field"), QObject::tr("Latest value"),
                    QObject::tr("Source generation"), QObject::tr("Receive time · µs")});
    device_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    dev->addWidget(device_);
}

} // namespace ui
