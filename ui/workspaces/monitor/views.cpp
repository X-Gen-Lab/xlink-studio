#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildTraffic() {
    auto ins = page("traffic", tr("协议分析"));
    auto split = new QSplitter(Qt::Vertical);
    table_ = new QTableView;
    auto filter = new QLineEdit;
    filter->setObjectName("documentSearch");
    filter->setPlaceholderText(tr("domain == 1 && node == 20"));
    ins->addWidget(filter);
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
}

void MainWindow::buildScope() {
    auto sc = page("scope", tr("实时示波器"));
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
}

void MainWindow::buildDevices() {
    auto dev = page("devices", tr("设备观测"));
    device_ = tree({"Flow / 字段", "最新值", "源代次", "接收时间 · µs"});
    device_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    dev->addWidget(device_);
}

} // namespace ui
