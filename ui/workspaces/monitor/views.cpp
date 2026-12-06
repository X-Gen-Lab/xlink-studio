#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildTraffic() {
    auto ins = page("traffic", tr("协议分析"));
    auto split = new QSplitter(Qt::Vertical);
    table_ = new QTableView;
    auto filter = new QLineEdit;
    filter->setObjectName("documentSearch");
    filter->setPlaceholderText("筛选 CAN ID、状态或十六进制数据");
    ins->addWidget(filter);
    auto proxy = new QSortFilterProxyModel(table_);
    proxy->setSourceModel(&traffic_);
    proxy->setFilterKeyColumn(-1);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    table_->setModel(proxy);
    connect(filter, &QLineEdit::textChanged, proxy, &QSortFilterProxyModel::setFilterFixedString);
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
