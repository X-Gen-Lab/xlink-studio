#include "transactions.hpp"
#include <QtWidgets>
using namespace studio;
namespace ui {
namespace {
QString display(const Json& v) {
    return QString::fromStdString(v.is_string() ? v.get<std::string>() : v.dump());
}
const QStringList headers{"操作", "服务", "本地状态", "远端结果", "交付证据", "协议尝试"};
} // namespace
int TransactionTableModel::rowCount(const QModelIndex& p) const {
    return p.isValid() ? 0 : int(rows_.size());
}
int TransactionTableModel::columnCount(const QModelIndex& p) const {
    return p.isValid() ? 0 : int(headers.size());
}
const Json* TransactionTableModel::row(int i) const {
    return i >= 0 && i < rowCount() ? &rows_[i] : nullptr;
}
QVariant TransactionTableModel::headerData(int i, Qt::Orientation o, int role) const {
    if (o == Qt::Horizontal && role == Qt::DisplayRole && i >= 0 && i < headers.size())
        return headers[i];
    return {};
}
QVariant TransactionTableModel::data(const QModelIndex& index, int role) const {
    auto* item = row(index.row());
    if (!item || role != Qt::DisplayRole || index.column() < 0 || index.column() >= columnCount())
        return {};
    if (index.column() == 5)
        return int(item->at("attempts_us").size());
    if (index.column() == 4 && item->at("state") != "settled")
        return QStringLiteral("—");
    static constexpr const char* keys[] = {"operation", "service", "state", "remote", "completion"};
    return display(item->at(keys[index.column()]));
}
void TransactionTableModel::replace(const std::vector<TransactionSnapshot>& incoming) {
    std::vector<Json> rows;
    rows.reserve(incoming.size());
    for (auto& item : incoming)
        rows.push_back(item.json());
    if (rows == rows_)
        return;
    bool same = rows.size() == rows_.size();
    for (size_t i = 0; same && i < rows.size(); ++i)
        same = rows[i]["operation"] == rows_[i]["operation"];
    if (same) {
        rows_.swap(rows);
        Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    } else {
        beginResetModel();
        rows_.swap(rows);
        endResetModel();
    }
}
TransactionPresenter::TransactionPresenter(OpenPort open)
    : manager_(std::move(open), make_provider_wait) {}
void TransactionPresenter::open(const Deployment& d, uint32_t service, const std::string& source,
                                const std::string& proof, const Path& store) {
    const auto& r = d.service(service);
    if (connected() || source.empty() || proof.empty())
        throw std::invalid_argument("需要接口名称和链路隔离依据");
    PortConfig port{source, d.ingress(r.interface), PortMode::Participant,
                    NodeIdentity::from(r.source)};
    TransactionActivation activation{store.empty() ? default_generation_store() : store, proof};
    auto id = manager_.open({DeploymentSnapshot(d), {port}, 32, 1024, std::move(activation)});
    try {
        manager_.start(id);
    } catch (...) {
        manager_.close(id);
        throw;
    }
    session_ = id;
    cursor_ = 0;
}
std::vector<TransactionSnapshot> TransactionPresenter::stop() {
    if (!session_)
        return {};
    auto id = *session_;
    manager_.stop(id);
    auto rows = manager_.transactions(id);
    manager_.close(id);
    session_.reset();
    return rows;
}
OperationId TransactionPresenter::submit(const Deployment& d, uint32_t id, const Json& fields,
                                         uint32_t timeout, std::string key) {
    auto payload = encode_fields(d.schema(d.service(id).request_schema), fields);
    return manager_.submitTransaction(session_.value(), id, std::move(payload),
                                      transaction_now() + timeout, std::move(key));
}
void TransactionPresenter::cancel(OperationId op) {
    manager_.cancelTransaction(session_.value(), op);
}
void TransactionPresenter::forget(OperationId op) {
    manager_.forgetTransaction(session_.value(), op);
}
std::optional<std::vector<TransactionSnapshot>> TransactionPresenter::updates() {
    auto id = session_.value();
    auto info = manager_.inspect(id);
    if (!info.error.empty())
        throw std::runtime_error(info.error);
    // The selected operation retains its feedback anchor independently of the display event queue.
    manager_.takeEvents(id, 1024);
    auto changes = manager_.transactionChanges(id, cursor_);
    if (changes.cursor == cursor_)
        return {};
    auto rows = manager_.transactions(id);
    cursor_ = changes.cursor;
    return rows;
}
TransactionWorkspace::TransactionWorkspace(const Deployment& deployment, OpenPort open, Path store)
    : presenter_(std::move(open)), deployment_(deployment), store_(std::move(store)) {
    auto* box = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    box->addLayout(form);
    services_ = new QComboBox;
    services_->setObjectName("service");
    form->addRow("业务服务", services_);
    identity_ = new QLabel;
    form->addRow("端点与接口", identity_);
    port_ = new QLineEdit;
    port_->setObjectName("port");
    port_->setPlaceholderText("vcan0 或 qtcan://virtualcan/can1?fd=1");
    form->addRow("CAN 接口", port_);
    reference_ = new QLineEdit;
    reference_->setObjectName("reference");
    reference_->setPlaceholderText("旧队列已排空、双方已确认映射的部署记录");
    form->addRow("隔离依据", reference_);
    toggle_ = new QPushButton;
    toggle_->setObjectName("connect");
    form->addRow(toggle_);
    fields_ = new QLineEdit;
    form->addRow("请求字段 · 原始整数", fields_);
    key_ = new QLineEdit;
    key_->setMaxLength(128);
    form->addRow("业务操作键（可选）", key_);
    timeout_ = new QSpinBox;
    timeout_->setObjectName("timeout");
    timeout_->setRange(1, 3600000);
    timeout_->setValue(2000);
    timeout_->setSuffix(" ms");
    form->addRow("本地等待期限", timeout_);
    auto* buttons = new QHBoxLayout;
    box->addLayout(buttons);
    submit_ = new QPushButton("发起事务");
    submit_->setObjectName("submit");
    cancel_ = new QPushButton("取消本地等待");
    forget_ = new QPushButton("移除已结算记录");
    for (auto* b : {submit_, cancel_, forget_})
        buttons->addWidget(b);
    table_ = new QTableView;
    table_->setModel(&model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    box->addWidget(table_, 2);
    details_ = new QPlainTextEdit;
    details_->setReadOnly(true);
    box->addWidget(details_, 1);
    status_ = new QLabel;
    status_->setWordWrap(true);
    box->addWidget(status_);
    auto action = [this](QPushButton* button, auto fn) {
        connect(button, &QPushButton::clicked, this, [this, fn] {
            try {
                fn();
            } catch (const std::exception& e) {
                status_->setText(QString::fromUtf8(e.what()));
            }
            controls();
        });
    };
    connect(services_, &QComboBox::currentIndexChanged, this, [this] { describe(); });
    connect(table_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this] { selection(); });
    action(toggle_, [this] {
        if (presenter_.connected()) {
            model_.replace(presenter_.stop());
            selection();
            if (auto* items = qobject_cast<QStandardItemModel*>(services_->model()))
                for (int i = 0; i < services_->count(); ++i)
                    items->item(i)->setEnabled(true);
            status_->setText("参与会话已关闭");
        } else {
            presenter_.open(deployment_, services_->currentData().toUInt(),
                            port_->text().trimmed().toStdString(),
                            reference_->text().trimmed().toStdString(), store_);
            auto& selected = deployment_.service(services_->currentData().toUInt());
            if (auto* items = qobject_cast<QStandardItemModel*>(services_->model()))
                for (int i = 0; i < services_->count(); ++i) {
                    auto& other = deployment_.service(services_->itemData(i).toUInt());
                    items->item(i)->setEnabled(other.interface == selected.interface &&
                                               NodeIdentity::from(other.source) ==
                                                   NodeIdentity::from(selected.source));
                }
            model_.replace({});
            status_->setText("事务参与会话已打开");
        }
    });
    action(submit_, [this] {
        auto id = presenter_.submit(deployment_, services_->currentData().toUInt(),
                                    Json::parse(fields_->text().toStdString()),
                                    uint32_t(timeout_->value()) * 1000, key_->text().toStdString());
        refresh();
        table_->selectRow(model_.rowCount() - 1);
        status_->setText(QString("操作 %1 已受理").arg(id));
    });
    action(cancel_, [this] {
        if (auto* r = model_.row(table_->currentIndex().row()))
            presenter_.cancel(r->at("operation"));
        refresh();
    });
    action(forget_, [this] {
        if (auto* r = model_.row(table_->currentIndex().row()))
            presenter_.forget(r->at("operation"));
        refresh();
    });
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible() && presenter_.connected())
            try {
                refresh();
            } catch (const std::exception& e) {
                status_->setText(QString::fromUtf8(e.what()));
            }
    });
    timer->start(100);
    projectChanged();
}
void TransactionWorkspace::projectChanged() {
    presenter_.stop();
    model_.replace({});
    services_->clear();
    for (auto& s : deployment_.services)
        if (s.kind != "STREAM")
            services_->addItem(QString::fromStdString(s.name + " · " + s.kind), s.id);
    status_->setText(services_->count() ? "事务参与会话已关闭" : "工程中尚未声明可靠业务服务");
    describe();
    controls();
}
void TransactionWorkspace::describe() {
    if (services_->currentIndex() < 0) {
        fields_->clear();
        identity_->clear();
        return;
    }
    auto& r = deployment_.service(services_->currentData().toUInt());
    auto& schema = deployment_.schema(r.request_schema);
    Json values = Json::object();
    for (auto& f : schema.fields)
        values[f.name] = 0;
    fields_->setText(display(values));
    identity_->setText(QString("域 %1  ·  %2/%3 → %4/%5  ·  接口 %6  ·  %7")
                           .arg(r.source.domain)
                           .arg(r.source.node)
                           .arg(r.source.endpoint)
                           .arg(r.target.node)
                           .arg(r.target.endpoint)
                           .arg(r.interface)
                           .arg(QString::fromStdString(r.mode)));
}
void TransactionWorkspace::refresh() {
    auto* old = model_.row(table_->currentIndex().row());
    auto selected = old ? old->at("operation").get<OperationId>() : 0;
    auto updates = presenter_.updates();
    if (!updates)
        return;
    model_.replace(*updates);
    if (!table_->currentIndex().isValid() && selected)
        for (int i = 0; i < model_.rowCount(); ++i)
            if (model_.row(i)->at("operation") == selected) {
                table_->selectRow(i);
                break;
            }
    selection();
}
void TransactionWorkspace::selection() {
    auto* r = model_.row(table_->currentIndex().row());
    auto text = r ? QString::fromStdString(r->dump(2)) : QString{};
    if (details_->toPlainText() != text)
        details_->setPlainText(text);
    controls();
}
void TransactionWorkspace::controls() {
    bool active = presenter_.connected();
    services_->setEnabled(services_->count() > 0);
    port_->setEnabled(!active);
    reference_->setEnabled(!active);
    toggle_->setText(active ? "关闭参与会话" : "打开事务参与会话");
    toggle_->setEnabled(services_->count() > 0);
    submit_->setEnabled(active);
    auto* r = model_.row(table_->currentIndex().row());
    bool pending = r && (r->at("state") == "admitted" || r->at("state") == "waiting_feedback");
    cancel_->setEnabled(active && pending);
    forget_->setEnabled(active && r && !pending);
}
} // namespace ui
