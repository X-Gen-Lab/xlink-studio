#include "../ui/network.hpp"
#include "../ui/runner.hpp"
#include "../ui/streams.hpp"
#include "../ui/traffic.hpp"
#include "../ui/transactions.hpp"
#include "default.hpp"
#include <QtWidgets>
#include <set>
using namespace studio;
using namespace ui;
class Studio : public QMainWindow {
    Deployment project_ = Deployment::example();
    bool explicit_project_{};
    TransactionWorkspace* transactions_{};
    StreamWorkspace* streams_{};
    NetworkInspector* network_inspector_{};
    Runner runner_;
    Path capture_, replay_;
    Traffic traffic_;
    Scope* scope_{};
    QGridLayout* charts_{};
    std::vector<Scope*> pinned_;
    void clear_charts() {
        for (auto* chart : pinned_)
            delete chart;
        pinned_.clear();
        scope_->clear();
    }
    void bind_chart(Scope* chart) {
        auto selected = signal_->currentData().toList();
        if (selected.size() == 3)
            chart->select(selected[0].toUInt(), selected[1].toUInt(),
                          selected[2].toString().toStdString());
        else
            chart->select(0, 0, {});
    }
    QTableView* table_{};
    QTreeWidget* topology_{};
    QTreeWidget *network_{}, *device_{}, *fields_{};
    QPlainTextEdit *schema_{}, *console_output_{};
    QTextBrowser* bytes_{};
    QComboBox *signal_{}, *fault_{}, *rate_{};
    QSpinBox *seed_{}, *count_{}, *seek_{};
    QLineEdit *can_{}, *data_{};
    QCheckBox *fd_{}, *freeze_{};
    QStackedWidget* pages_{};
    QListWidget* nav_{};
    QLabel *status_{}, *connection_{}, *counters_{};
    QTimer timer_;
    Json selected_;
    std::string source_;
    std::map<std::string, QTreeWidgetItem*> device_rows_;
    static Path path(QString s) {
        return QFileInfo(s).filesystemFilePath();
    }
    static QTreeWidget* tree(QStringList headings) {
        auto t = new QTreeWidget;
        t->setHeaderLabels(headings);
        t->setAlternatingRowColors(true);
        t->setRootIsDecorated(false);
        return t;
    }
    template <class F> QPushButton* button(QString text, F fn) {
        auto b = new QPushButton(text);
        connect(b, &QPushButton::clicked, this, [this, fn] { guard(fn); });
        return b;
    }
    template <class F> void guard(F fn) {
        try {
            fn();
        } catch (const std::exception& e) {
            status_->setText(qs(e.what()));
        }
    }
    QVBoxLayout* page(QString title) {
        auto w = new QWidget;
        auto box = new QVBoxLayout(w);
        box->setContentsMargins(20, 16, 20, 16);
        box->setSpacing(10);
        auto label = new QLabel(title);
        label->setStyleSheet("font-size:22px;font-weight:600;color:#123647");
        box->addWidget(label);
        pages_->addWidget(w);
        return box;
    }
    void projection(const Deployment& d) {
        network_inspector_->setProject(d);
        network_->clear();
        topology_->clear();
        for (const auto& device : d.devices) {
            auto* device_item = new QTreeWidgetItem(
                topology_, {device.name.empty() ? "物理设备待关联" : qs(device.name),
                            device.uid.empty() ? "UID 未提供" : qs(device.uid)});
            for (const auto& runtime : device.runtimes) {
                auto* runtime_item = new QTreeWidgetItem(
                    device_item,
                    {runtime.name.empty() ? "执行域未知" : qs(runtime.name), "Runtime"});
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
            auto row = new QTreeWidgetItem(network_, {qs(d.link(binding.interface).name) +
                                                          QString(" / %1").arg(binding.interface),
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
        schema_->setPlainText(qs(d.document.dump(2)));
        for (int i = 0; i < network_->columnCount(); i++)
            network_->resizeColumnToContents(i);
    }
    void launch(std::string source, Deployment d, Simulation sim = {}, uint64_t seek = 0) {
        IngressIdentity ingress;
        if (source != "virtual" && source != "replay" && !d.legacy_input) {
            auto id = d.interfaces.front().id;
            if (d.interfaces.size() > 1) {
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
        runner_.clear();
        traffic_.clear();
        fields_->clear();
        bytes_->clear();
        selected_ = nullptr;
        scope_->clear();
        projection(d);
        source_ = source;
        connection_->setText(qs(source + "  /  " + d.link_label()));
        status_->setText("运行中");
        auto dest = source == "replay" ? Path{} : capture_;
        runner_.start(d, source, replay_, dest, sim, seek, ingress);
        if (source != "replay")
            capture_.clear();
    }
    void start_sim() {
        Simulation sim;
        sim.count = count_->value();
        sim.seed = seed_->value();
        sim.fault = fault_->currentText().toStdString();
        launch("virtual", project_, sim);
    }
    void open_replay() {
        auto folder = QFileDialog::getExistingDirectory(this, "打开采集会话");
        if (folder.isEmpty())
            return;
        replay_ = path(folder);
        Replay test(replay_);
        launch("replay", test.deployment());
        nav_->setCurrentRow(7);
    }
    void show_bytes(uint64_t id, int start = -1, int length = 0) {
        auto f = traffic_.frame(id);
        if (!f) {
            bytes_->setPlainText("原始记录已离开显示窗口，可在采集文件中定位。");
            return;
        }
        QString html = "<p>记录 " + QString::number(id) + " · CAN " + QString::number(f->can, 16) +
                       "</p><pre>";
        auto bytes = f->bytes();
        for (int i = 0; i < int(std::min<size_t>(bytes.size(), 4096)); i++) {
            auto s = QString("%1 ").arg(bytes[i], 2, 16, QChar('0')).toUpper();
            html +=
                (i >= start && i < start + length ? "<b style='background:#baeada'>" + s + "</b>"
                                                  : s);
        }
        bytes_->setHtml(html + "</pre>");
    }
    void select(int row) {
        if (row < 0 || row >= traffic_.rowCount())
            return;
        auto& o = traffic_.at(row);
        selected_ = o.json();
        fields_->clear();
        show_bytes(o.raw.id);
        for (auto& [k, v] : o.detail.items()) {
            if (k == "fields" || k == "source_records")
                continue;
            new QTreeWidgetItem(fields_, {qs(k), qs(v.dump())});
        }
        for (auto& f : o.detail.value("fields", Json::array())) {
            auto item = new QTreeWidgetItem(
                fields_, {qs(f.at("name")),
                          qs(f.at("value").dump() + " " + f.at("unit").get<std::string>())});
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
    void drain() {
        std::deque<Observation> batch;
        std::string note;
        runner_.drain(batch, note);
        for (auto& o : batch) {
            if (!freeze_->isChecked()) {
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
        if (!note.empty())
            status_->setText(qs(note));
        counters_->setText(QString("记录 %1   ·   显示队列覆盖 %2")
                               .arg(runner_.seen.load())
                               .arg(runner_.omitted.load()));
    }

  public:
    Studio() {
        setWindowTitle("XLink Studio");
        resize(1220, 760);
        auto root = new QWidget;
        auto row = new QHBoxLayout(root);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(0);
        nav_ = new QListWidget;
        nav_->setFixedWidth(158);
        nav_->addItems({"Network   网络", "Console   通信", "Inspector   协议", "Scope   示波器",
                        "Device   设备", "Schema   定义", "Lab   仿真", "Replay   回放",
                        "Transactions   事务", "Streams   传输"});
        nav_->setStyleSheet(
            "QListWidget{background:#173543;color:#e5f0f2;border:0;padding-top:15px}QListWidget::"
            "item{padding:12px 7px}QListWidget::item:selected{background:#256354;color:white}");
        pages_ = new QStackedWidget;
        row->addWidget(nav_);
        row->addWidget(pages_, 1);
        setCentralWidget(root);
        auto bar = addToolBar("会话");
        bar->setMovable(false);
        auto action = [&](QString name, auto fn) {
            connect(bar->addAction(name), &QAction::triggered, this, [this, fn] { guard(fn); });
        };
        action("打开工程", [&] {
            auto s = QFileDialog::getOpenFileName(this, "打开部署清单", {}, "JSON (*.json)");
            if (s.isEmpty())
                return;
            auto d = Deployment::load(path(s));
            Engine valid(d);
            runner_.clear();
            project_ = d;
            transactions_->projectChanged();
            streams_->projectChanged();
            explicit_project_ = true;
            traffic_.clear();
            scope_->clear();
            fields_->clear();
            bytes_->clear();
            projection(d);
            connection_->setText("离线");
            status_->setText("已载入部署");
        });
        action("独立会话窗口", [&] {
            auto* w = new Studio;
            w->setAttribute(Qt::WA_DeleteOnClose);
            w->show();
        });
#ifdef STUDIO_QT_IO
        action("连接其他接口…", [&] {
            bool ok = false;
            auto uri = QInputDialog::getText(
                this, "原始数据采集",
                "qtcan://插件/设备、udp://IP:端口、tcp://IP:端口 或 uart:///设备",
                QLineEdit::Normal, "udp://127.0.0.1:9900", &ok);
            if (!ok || uri.isEmpty())
                return;
            auto j = project_.document;
            if (!uri.startsWith("qtcan://") || !explicit_project_) {
                j["flows"] = Json::array();
                if (j.at("format") == 2)
                    j["bindings"] = Json::array();
            }
            if (j.at("format") == 1)
                j["link"] = uri.toStdString();
            launch(uri.toStdString(), Deployment::parse(j));
        });
#endif
        action("虚拟连接", [&] { start_sim(); });
#ifdef STUDIO_SOCKETCAN
        action("连接 CAN", [&] {
            bool ok = false;
            auto name = QInputDialog::getText(this, "SocketCAN · 软件只读", "已配置的接口",
                                              QLineEdit::Normal, "can0", &ok);
            if (!ok || name.isEmpty())
                return;
            auto d = project_;
            if (!explicit_project_) {
                auto j = d.document;
                j["flows"] = Json::array();
                if (j.at("format") == 2)
                    j["bindings"] = Json::array();
                d = Deployment::parse(j);
            }
            launch(name.toStdString(), d);
        });
#endif
        action("记录到…", [&] {
            auto dest = QFileDialog::getSaveFileName(this, "下一次连接的采集目录", {},
                                                     "XLink 会话 (*.xcap)");
            if (dest.isEmpty())
                return;
            capture_ = path(dest);
            if (std::filesystem::exists(capture_)) {
                capture_.clear();
                throw std::runtime_error("请选择新的目录名");
            }
            status_->setText("下一次实时或虚拟连接将记录到 " + dest);
        });
        action("打开记录", [&] { open_replay(); });
        action("停止", [&] {
            runner_.stop();
            status_->setText("已停止");
        });
        status_ = new QLabel("就绪");
        connection_ = new QLabel("离线");
        counters_ = new QLabel;
        statusBar()->addWidget(connection_);
        statusBar()->addWidget(status_, 1);
        statusBar()->addPermanentWidget(counters_);
        auto net = page("网络与 Flow");
        network_ = tree({"链路", "Flow", "绑定", "源节点 → 目的节点", "Schema"});
        auto topology = new QSplitter(Qt::Vertical);
        topology_ = tree({"部署对象", "身份依据"});
        topology_->setRootIsDecorated(true);
        topology_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        topology->addWidget(topology_);
        topology->addWidget(network_);
        network_inspector_ = new NetworkInspector;
        topology->insertWidget(0, network_inspector_);
        net->addWidget(topology);
        auto console = page("通信控制台");
        auto form = new QFormLayout;
        can_ = new QLineEdit("0x08000123");
        data_ = new QLineEdit("0403020185ff2d00");
        fd_ = new QCheckBox("CAN FD");
        form->addRow("扩展 CAN ID", can_);
        form->addRow("数据 · HEX", data_);
        form->addRow(fd_);
        console->addLayout(form);
        auto makeframe = [this] {
            Frame f;
            f.id = 1;
            f.can = number(can_->text().toStdString());
            auto b = unhex(data_->text().trimmed().toStdString());
            if (f.can > 0x1fffffff || (!fd_->isChecked() && b.size() > 8))
                throw std::invalid_argument("无效 CAN 帧");
            f.size = b.size();
            f.dlc = dlc_for_size(b.size());
            if (fd_->isChecked())
                f.flags |= FD;
            std::copy(b.begin(), b.end(), f.data.begin());
            return f;
        };
        console->addWidget(button("在独立会话中解析", [=, this] {
            Engine e(project_);
            console_output_->setPlainText(qs(e.ingest(makeframe()).json().dump(2)));
        }));
#if defined(STUDIO_SOCKETCAN) || defined(STUDIO_QT_IO)
        console->addWidget(button("向指定接口发送一帧…", [=, this] {
            auto f = makeframe();
            bool ok = false;
            auto iface = QInputDialog::getText(this, "Participant", "目标 CAN 接口",
                                               QLineEdit::Normal, "", &ok);
            if (!ok || iface.isEmpty())
                return;
            if (QMessageBox::question(this, "确认发送",
                                      iface + "   ID " + can_->text() + "   " + data_->text(),
                                      QMessageBox::Yes | QMessageBox::Cancel,
                                      QMessageBox::Cancel) == QMessageBox::Yes) {
                auto result = submit_one(iface.toStdString(), f);
                console_output_->setPlainText(qs(result));
            }
        }));
#endif
        console_output_ = new QPlainTextEdit;
        console_output_->setReadOnly(true);
        console->addWidget(console_output_);
        auto ins = page("协议分析");
        auto split = new QSplitter(Qt::Vertical);
        table_ = new QTableView;
        auto filter = new QLineEdit;
        filter->setPlaceholderText("筛选 CAN ID、状态或十六进制数据");
        ins->addWidget(filter);
        auto proxy = new QSortFilterProxyModel(table_);
        proxy->setSourceModel(&traffic_);
        proxy->setFilterKeyColumn(-1);
        proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
        table_->setModel(proxy);
        connect(filter, &QLineEdit::textChanged, proxy,
                &QSortFilterProxyModel::setFilterFixedString);
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->horizontalHeader()->setStretchLastSection(true);
        split->addWidget(table_);
        auto bottom = new QSplitter;
        fields_ = tree({"字段", "值"});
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
        auto sc = page("实时示波器");
        signal_ = new QComboBox;
        freeze_ = new QCheckBox("冻结显示");
        auto controls = new QHBoxLayout;
        controls->addWidget(signal_, 1);
        controls->addWidget(freeze_);
        auto pane = new QWidget;
        charts_ = new QGridLayout(pane);
        scope_ = new Scope;
        scope_->setMinimumHeight(200);
        charts_->addWidget(scope_, 0, 0);
        controls->addWidget(button("固定曲线", [&] {
            if (signal_->currentIndex() < 0 || pinned_.size() >= 31)
                return;
            auto* chart = new Scope;
            bind_chart(chart);
            chart->setMinimumHeight(185);
            auto n = pinned_.size() + 1;
            charts_->addWidget(chart, int(n / 2), int(n % 2));
            pinned_.push_back(chart);
        }));
        controls->addWidget(button("移除固定曲线", [&] { clear_charts(); }));
        sc->addLayout(controls);
        auto scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setWidget(pane);
        sc->addWidget(scroll, 1);
        connect(signal_, &QComboBox::currentIndexChanged, this, [&](int) { bind_chart(scope_); });
        auto dev = page("设备观测");
        device_ = tree({"Flow / 字段", "最新值", "源代次", "接收时间 · µs"});
        device_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        dev->addWidget(device_);
        auto sch = page("部署与 Schema");
        schema_ = new QPlainTextEdit;
        schema_->setLineWrapMode(QPlainTextEdit::NoWrap);
        sch->addWidget(schema_);
        sch->addWidget(button("校验并另存工程…", [&] {
            auto d = Deployment::parse(Json::parse(schema_->toPlainText().toStdString()));
            Engine valid(d);
            auto file = QFileDialog::getSaveFileName(this, "另存部署清单", {}, "JSON (*.json)");
            if (file.isEmpty())
                return;
            QSaveFile out(file);
            auto content = QByteArray::fromStdString(d.document.dump(2));
            if (!out.open(QIODevice::WriteOnly) || out.write(content) != content.size() ||
                !out.commit())
                throw std::runtime_error("保存失败");
            status_->setText("部署已校验并保存");
        }));
        sch->addWidget(button("导出上游 IDL…", [&] {
            auto d = Deployment::parse(Json::parse(schema_->toPlainText().toStdString()));
            QStringList flows;
            for (auto& f : d.flows)
                flows << QString::number(f.id);
            if (flows.isEmpty())
                throw std::invalid_argument("缺少 Flow");
            bool ok = false;
            auto id = QInputDialog::getItem(this, "导出上游 IDL", "Flow", flows, 0, false, &ok);
            if (!ok)
                return;
            auto name = QInputDialog::getText(this, "导出上游 IDL", "类型名称", QLineEdit::Normal,
                                              "Velocity", &ok);
            if (!ok)
                return;
            auto doc = upstream_idl(d, id.toUInt(), name.toStdString());
            auto file = QFileDialog::getSaveFileName(this, "保存 IDL", {}, "JSON (*.json)");
            if (file.isEmpty())
                return;
            QSaveFile out(file);
            auto bytes = QByteArray::fromStdString(doc.dump(2));
            if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() ||
                !out.commit())
                throw std::runtime_error("写入 IDL 失败");
        }));
        auto lab = page("确定性仿真");
        auto labform = new QFormLayout;
        count_ = new QSpinBox;
        count_->setRange(1, 10000000);
        count_->setValue(1000);
        seed_ = new QSpinBox;
        seed_->setRange(0, INT_MAX);
        seed_->setValue(1);
        fault_ = new QComboBox;
        fault_->addItems({"none", "duplicate", "drop-last", "delay", "corrupt"});
        labform->addRow("样本数", count_);
        labform->addRow("随机种子", seed_);
        labform->addRow("故障", fault_);
        lab->addLayout(labform);
        lab->addWidget(button("运行仿真", [&] { start_sim(); }));
        lab->addWidget(button("Flow 实时预算…", [&] {
            QDialog dialog(this);
            dialog.setWindowTitle("Flow 准入预算");
            dialog.resize(640, 560);
            QVBoxLayout layout(&dialog);
            auto* input = new QPlainTextEdit(QString::fromUtf8(example_budget));
            auto* answer = new QLabel;
            answer->setWordWrap(true);
            auto* calculate = new QPushButton("按当前输入计算");
            layout.addWidget(input);
            layout.addWidget(calculate);
            layout.addWidget(answer);
            auto evaluate = [&] {
                try {
                    auto result = budget(Json::parse(input->toPlainText().toStdString()));
                    if (result.at("status") == "ok") {
                        answer->setText(
                            QString("模型信道上界 %1 µs    采用上界 %2 µs    截止余量 %3 µs")
                                .arg(result.at("channel_us").get<unsigned>())
                                .arg(result.at("adoption_us").get<unsigned>())
                                .arg(result.at("slack_us").get<unsigned>()));
                    } else
                        answer->setText("模型未证实 · " + qs(result.at("status")));
                } catch (const std::exception& e) {
                    answer->setText(qs(e.what()));
                }
            };
            connect(calculate, &QPushButton::clicked, &dialog, evaluate);
            evaluate();
            dialog.exec();
        }));
        lab->addStretch();
        auto rep = page("离线回放");
        rep->addWidget(button("打开会话目录…", [&] { open_replay(); }));
        rate_ = new QComboBox;
        rate_->addItems({"1×", "2×", "4×", "8×"});
        connect(rate_, &QComboBox::currentIndexChanged, this,
                [&](int i) { runner_.speed = 1u << i; });
        rep->addWidget(rate_);
        rep->addWidget(button("暂停 / 继续", [&] {
            if (source_ == "replay")
                runner_.paused = !runner_.paused.load();
        }));
        rep->addWidget(button("单步", [&] {
            if (source_ == "replay") {
                runner_.paused = true;
                ++runner_.steps;
            }
        }));
        seek_ = new QSpinBox;
        seek_->setRange(0, INT_MAX);
        seek_->setSuffix(" ms");
        rep->addWidget(seek_);
        rep->addWidget(button("重建状态并定位", [&] {
            if (!replay_.empty()) {
                Replay r(replay_);
                launch("replay", r.deployment(), {}, uint64_t(seek_->value()) * 1000);
            }
        }));
        rep->addStretch();
        transactions_ = new TransactionWorkspace(project_);
        page("Transactions · 事务")->addWidget(transactions_);
        streams_ = new StreamWorkspace(project_);
        page("Streams · 对象传输")->addWidget(streams_);
        connect(nav_, &QListWidget::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
        nav_->setCurrentRow(0);
        projection(project_);
        connect(&timer_, &QTimer::timeout, this, [&] { drain(); });
        timer_.start(33);
    }
    bool multi_interface_self_test(const Path& project) {
        auto d = Deployment::load(project);
        launch("virtual", d);
        QElapsedTimer t;
        t.start();
        while (runner_.running && t.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        drain();
        if (runner_.running || network_->topLevelItemCount() != 2 || device_rows_.size() != 4)
            return false;
        std::set<InterfaceId> decoded;
        for (int i = 0; i < traffic_.rowCount(); ++i) {
            const auto& row = traffic_.at(i);
            if (row.state == "decoded" && row.evidence.channel)
                decoded.insert(row.evidence.channel->ingress.interface);
        }
        return decoded == std::set<InterfaceId>{10, 20};
    }
    bool self_test() {
        count_->setValue(2);
        start_sim();
        QElapsedTimer t;
        t.start();
        while (runner_.running && t.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        drain();
        if (traffic_.rowCount() != 2 || device_rows_.size() != 2)
            return false;
        nav_->setCurrentRow(2);
        select(0);
        return selected_["detail"]["fields"][0]["raw"] == -123 &&
               bytes_->toPlainText().contains("85 FF");
    }
};
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Studio w;
    w.show();
    if (app.arguments().contains("--self-test"))
        return w.self_test() ? 0 : 1;
    auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--multi-interface-self-test")
        return w.multi_interface_self_test(QFileInfo(args[2]).filesystemFilePath()) ? 0 : 1;
    return app.exec();
}
