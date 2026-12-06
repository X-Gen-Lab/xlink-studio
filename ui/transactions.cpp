#include "transactions.hpp"
#include <QtWidgets>
#include <cmath>
#include <limits>
using namespace studio;
namespace ui {
namespace {
QString display(const Json& v) {
    return QString::fromStdString(v.is_string() ? v.get<std::string>() : v.dump());
}
const QStringList headers{"操作",    QObject::tr("Service"), "本地状态", "远端结果", "交付证据",
                          "协议尝试"};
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
void TransactionPresenter::open(const Deployment& d, uint32_t service, const std::string& source,
                                const std::string& proof, const Path& store) {
    const auto& r = d.service(service);
    if (closing() || connected() || source.empty() || proof.empty())
        throw std::invalid_argument("需要接口名称和链路隔离依据");
    PortConfig port{source, d.ingress(r.interface), PortMode::Participant,
                    NodeIdentity::from(r.source)};
    session_ = sessions_->attach(d, port, proof, store);
    cursor_ = 0;
    permitted_service_ = service;
}
void TransactionPresenter::stop() {
    if (!session_)
        return;
    auto id = *session_;
    session_.reset();
    closing_ = std::async(std::launch::async,
                          [controller = sessions_, id] { return controller->detach(id); });
}
std::optional<std::vector<TransactionSnapshot>> TransactionPresenter::closed() {
    if (!closing_.valid() ||
        closing_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return {};
    return closing_.get();
}
OperationId TransactionPresenter::submit(const Deployment& d, uint32_t id, const Json& fields,
                                         uint32_t timeout, std::string key) {
    if (id != permitted_service_)
        throw std::invalid_argument("Service outside transaction grant");
    auto payload = encode_fields(d.schema(d.service(id).request_schema), fields);
    return sessions_->host().submitTransaction(session_.value(), id, std::move(payload),
                                               transaction_now() + timeout, std::move(key));
}
void TransactionPresenter::cancel(OperationId op) {
    sessions_->host().cancelTransaction(session_.value(), op);
}
void TransactionPresenter::forget(OperationId op) {
    sessions_->host().forgetTransaction(session_.value(), op);
}
std::optional<std::vector<TransactionSnapshot>> TransactionPresenter::updates() {
    auto id = session_.value();
    auto info = sessions_->host().inspect(id);
    if (!info.error.empty())
        throw std::runtime_error(info.error);
    // The selected operation retains its feedback anchor independently of the display event queue.
    auto changes = sessions_->host().transactionChanges(id, cursor_);
    if (changes.cursor == cursor_)
        return {};
    auto rows = sessions_->host().transactions(id);
    cursor_ = changes.cursor;
    return rows;
}
TransactionWorkspace::TransactionWorkspace(const Deployment& deployment,
                                           std::shared_ptr<SessionController> sessions, Path store)
    : presenter_(std::move(sessions)), deployment_(deployment), store_(std::move(store)) {
    auto* box = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    box->addLayout(form);
    services_ = new QComboBox;
    services_->setObjectName("service");
    form->addRow(QObject::tr("Service contract"), services_);
    identity_ = new QLabel;
    form->addRow(QObject::tr("Endpoints and interface"), identity_);
    port_ = new QLineEdit;
    port_->setObjectName("port");
    port_->setPlaceholderText("vcan0 或 qtcan://virtualcan/can1?fd=1");
    form->addRow(QObject::tr("CAN interface"), port_);
    reference_ = new QLineEdit;
    reference_->setObjectName("reference");
    reference_->setPlaceholderText("旧队列已排空、双方已确认映射的部署记录");
    form->addRow(QObject::tr("Isolation evidence"), reference_);
    toggle_ = new QPushButton;
    toggle_->setObjectName("connect");
    form->addRow(toggle_);
    units_ = new QComboBox;
    units_->addItems({tr("Raw integer"), tr("Physical value")});
    form->addRow(tr("Input units"), units_);
    requestForm_ = new QFormLayout;
    form->addRow(requestForm_);
    preview_ = new QLabel;
    preview_->setWordWrap(true);
    preview_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Encoded request"), preview_);
    key_ = new QLineEdit;
    key_->setMaxLength(128);
    form->addRow(QObject::tr("Optional operation key"), key_);
    timeout_ = new QSpinBox;
    timeout_->setObjectName("timeout");
    timeout_->setRange(1, 3600000);
    timeout_->setValue(2000);
    timeout_->setSuffix(" ms");
    form->addRow(QObject::tr("Local deadline"), timeout_);
    auto* buttons = new QHBoxLayout;
    box->addLayout(buttons);
    submit_ = new QPushButton(QObject::tr("Submit transaction"));
    submit_->setObjectName("submit");
    cancel_ = new QPushButton(QObject::tr("Cancel local wait"));
    forget_ = new QPushButton(QObject::tr("Remove settled operation"));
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
            discard_closed_ = false;
            presenter_.stop();
            status_->setText(tr("Closing session…"));
        } else {
            presenter_.open(deployment_, services_->currentData().toUInt(),
                            port_->text().trimmed().toStdString(),
                            reference_->text().trimmed().toStdString(), store_);
            model_.replace({});
            status_->setText("事务参与会话已打开");
        }
    });
    action(submit_, [this] {
        auto id = presenter_.submit(deployment_, services_->currentData().toUInt(), requestFields(),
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
        if (presenter_.closing()) {
            try {
                if (auto rows = presenter_.closed()) {
                    if (!discard_closed_) {
                        model_.replace(*rows);
                        selection();
                        status_->setText(tr("Session detached"));
                    }
                    controls();
                }
            } catch (const std::exception& e) {
                status_->setText(QString::fromUtf8(e.what()));
                controls();
            }
        }
        if (isVisible() && presenter_.connected())
            try {
                refresh();
            } catch (const std::exception& e) {
                status_->setText(QString::fromUtf8(e.what()));
            }
    });
    timer->start(100);
    connect(units_, &QComboBox::currentIndexChanged, this, [this] {
        for (auto* input : inputs_)
            input->setText("0");
        controls();
    });
    projectChanged();
}
void TransactionWorkspace::projectChanged() {
    discard_closed_ = true;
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
    inputs_.clear();
    while (requestForm_->rowCount())
        requestForm_->removeRow(0);
    if (services_->currentIndex() < 0) {
        preview_->clear();
        identity_->clear();
        return;
    }
    auto& r = deployment_.service(services_->currentData().toUInt());
    auto& schema = deployment_.schema(r.request_schema);
    for (const auto& f : schema.fields) {
        auto* input = new QLineEdit("0");
        input->setMaxLength(32);
        input->setObjectName("request." + QString::fromStdString(f.name));
        requestForm_->addRow(QString::fromStdString(f.name + "  [" + f.type + "] " + f.unit),
                             input);
        inputs_.push_back(input);
        connect(input, &QLineEdit::textChanged, this, [this] { controls(); });
    }
    controls();
    identity_->setText(QString("域 %1  ·  %2/%3 → %4/%5  ·  接口 %6  ·  %7")
                           .arg(r.source.domain)
                           .arg(r.source.node)
                           .arg(r.source.endpoint)
                           .arg(r.target.node)
                           .arg(r.target.endpoint)
                           .arg(r.interface)
                           .arg(QString::fromStdString(r.mode)));
}
Json TransactionWorkspace::requestFields() const {
    auto& svc = deployment_.service(services_->currentData().toUInt());
    auto& schema = deployment_.schema(svc.request_schema);
    Json raw = Json::object();
    if (inputs_.size() != schema.fields.size())
        throw std::logic_error("Schema selection changed");
    for (size_t i = 0; i < inputs_.size(); ++i) {
        const auto& f = schema.fields[i];
        auto text = inputs_[i]->text().trimmed();
        bool ok = false;
        qint64 value;
        if (units_->currentIndex() == 0) {
            value = text.toLongLong(&ok, 10);
        } else {
            auto physical = text.toDouble(&ok);
            auto units = physical / f.scale;
            if (!ok || !std::isfinite(units) || std::abs(units) > double(UINT32_MAX))
                throw std::out_of_range(f.name);
            value = qRound64(units);
            double tolerance = std::abs(units) * 2 * std::numeric_limits<double>::epsilon();
            ok = std::abs(units - value) <= tolerance;
        }
        if (!ok)
            throw std::invalid_argument("Value cannot be encoded in field " + f.name);
        raw[f.name] = value;
    }
    return raw;
}
bool TransactionWorkspace::preview() {
    if (services_->currentIndex() < 0) {
        preview_->clear();
        return false;
    }
    try {
        auto values = requestFields();
        const auto& svc = deployment_.service(services_->currentData().toUInt());
        auto bytes = encode_fields(deployment_.schema(svc.request_schema), values);
        preview_->setText(display(values) + "   HEX  " +
                          QString::fromStdString(hex(bytes.data(), bytes.size())));
        return true;
    } catch (const std::exception& e) {
        preview_->setText(QString::fromUtf8(e.what()));
        return false;
    }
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
    services_->setEnabled(!active && !presenter_.closing() && services_->count() > 0);
    port_->setEnabled(!active);
    reference_->setEnabled(!active);
    toggle_->setText(active ? QObject::tr("Close participant session")
                            : QObject::tr("Open transaction session"));
    toggle_->setEnabled(!presenter_.closing() && services_->count() > 0);
    auto valid = preview();
    submit_->setEnabled(active && valid);
    auto* r = model_.row(table_->currentIndex().row());
    bool pending = r && (r->at("state") == "admitted" || r->at("state") == "waiting_feedback");
    cancel_->setEnabled(active && pending);
    forget_->setEnabled(active && r && !pending);
}
} // namespace ui
