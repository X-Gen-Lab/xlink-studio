#include "streams.hpp"
#include <QtWidgets>
namespace ui {
using namespace studio;
void StreamPresenter::open(const Deployment& d, uint32_t id, bool receiver, const std::string& name,
                           const std::string& isolation, const Path& store) {
    if (pending() || connected() || name.empty() || isolation.empty())
        throw std::invalid_argument("请填写接口和链路隔离依据");
    auto& s = d.service(id);
    PortConfig port{name, d.ingress(s.interface), PortMode::Participant,
                    NodeIdentity::from(receiver ? s.target : s.source)};
    session_ = sessions_->attach(d, port, isolation, store);
}
void StreamPresenter::start(uint32_t service, TransferRequest r) {
    if (pending())
        throw std::runtime_error("transfer setup in progress");
    pending_ = std::async(
        std::launch::async, [this, session = session_, service, r = std::move(r)]() mutable {
            return sessions_->host().startTransfer(session, service, std::move(r));
        });
}
void StreamPresenter::poll() {
    if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        transfer_ = pending_.get();
    if (closing_.valid() && closing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        closing_.get();
}
TransferSnapshot StreamPresenter::snapshot() {
    return sessions_->host().transfer(session_, transfer_);
}
void StreamPresenter::pause(bool p) {
    sessions_->host().pauseTransfer(session_, transfer_, p);
}
void StreamPresenter::cancel() {
    sessions_->host().cancelTransfer(session_, transfer_);
}
void StreamPresenter::close() {
    if (!session_)
        return;
    auto session = std::exchange(session_, 0);
    transfer_ = 0;
    closing_ =
        std::async(std::launch::async, [this, session, pending = std::move(pending_)]() mutable {
            if (pending.valid())
                pending.wait();
            sessions_->detach(session);
        });
}
namespace {
Path filePath(QLineEdit* e) {
    return std::filesystem::u8path(e->text().trimmed().toStdString());
}
} // namespace
StreamWorkspace::StreamWorkspace(const Deployment& d, std::shared_ptr<SessionController> sessions,
                                 Path store)
    : deployment_(d), presenter_(std::move(sessions)), store_(std::move(store)) {
    auto* box = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    box->addLayout(form);
    auto line = [&](const char* name, const QString& title) {
        auto* field = new QLineEdit;
        field->setObjectName(name);
        form->addRow(title, field);
        return field;
    };
    service_ = new QComboBox;
    role_ = new QComboBox;
    role_->addItems({"发送对象", "接收对象"});
    role_->setObjectName("streamRole");
    auto* serviceRow = new QHBoxLayout;
    serviceRow->addWidget(service_);
    serviceRow->addWidget(role_);
    form->addRow("部署服务", serviceRow);
    port_ = line("streamPort", "CAN 接口");
    port_->setPlaceholderText("vcan0 或 qtcan://virtualcan/can1?fd=1");
    isolation_ = line("isolation", "链路隔离依据");
    authorization_ = line("authorization", "对象授权引用");
    connect_ = new QPushButton;
    connect_->setObjectName("streamConnect");
    form->addRow(connect_);
    file_ = new QLineEdit;
    file_->setObjectName("sourceFile");
    auto* browse = new QPushButton("选择并计算 SHA-256…");
    auto* fileRow = new QHBoxLayout;
    fileRow->addWidget(file_);
    fileRow->addWidget(browse);
    form->addRow("源文件", fileRow);
    descriptor_ = new QPlainTextEdit;
    descriptor_->setObjectName("descriptor");
    descriptor_->setMaximumHeight(56);
    descriptor_->setPlaceholderText(R"({"type":"file","size":123,"sha256":"…"})");
    form->addRow("对象描述", descriptor_);
    manifest_ = line("manifest", "本地传输清单");
    manifest_->setPlaceholderText("SQLite 文件路径");
    incoming_ = line("streamId", "接收的 Stream ID");
    checkpoint_ = line("checkpoint", "恢复检查点");
    checkpoint_->setPlaceholderText("需要恢复时填写受权的接收端清单路径");
    prepare_ = new QCheckBox("先分配流号，接收端就绪后点击继续");
    prepare_->setChecked(true);
    prepare_->setObjectName("prepareOnly");
    form->addRow(prepare_);
    auto* actions = new QHBoxLayout;
    box->addLayout(actions);
    start_ = new QPushButton("开始传输");
    start_->setObjectName("streamStart");
    pause_ = new QPushButton("暂停");
    cancel_ = new QPushButton("取消本地传输");
    save_ = new QPushButton("导出已验证对象…");
    for (auto* b : {start_, pause_, cancel_, save_})
        actions->addWidget(b);
    progress_label_ = new QLabel;
    box->addWidget(progress_label_);
    progress_ = new QProgressBar;
    progress_->setRange(0, 1000);
    progress_->setFormat("%p%");
    box->addWidget(progress_);
    auto* layers = new QGridLayout;
    QStringList labels{tr("Source read"), tr("Locally queued"), tr("Peer confirmed"),
                       tr("Durable checkpoint")};
    for (int i = 0; i < 4; ++i) {
        auto* bar = new QProgressBar;
        bar->setRange(0, 1000);
        bar->setFormat(tr("Unknown"));
        layers->addWidget(new QLabel(labels[i]), i / 2, (i % 2) * 2);
        layers->addWidget(bar, i / 2, (i % 2) * 2 + 1);
        evidence_[i] = bar;
    }
    box->addLayout(layers);
    detail_ = new QPlainTextEdit;
    detail_->setReadOnly(true);
    box->addWidget(detail_, 1);
    status_ = new QLabel;
    status_->setWordWrap(true);
    box->addWidget(status_);
    auto action = [this](QPushButton* b, auto fn) {
        connect(b, &QPushButton::clicked, this, [this, fn] {
            try {
                fn();
            } catch (const std::exception& e) {
                status_->setText(QString::fromUtf8(e.what()));
            }
            controls();
        });
    };
    action(connect_, [this] {
        if (presenter_.connected()) {
            presenter_.close();
            status_->setText("会话已关闭");
        } else {
            presenter_.open(deployment_, service_->currentData().toUInt(),
                            role_->currentIndex() == 1, port_->text().toStdString(),
                            isolation_->text().toStdString(), store_);
            status_->setText("参与会话已打开");
        }
    });
    action(browse, [this] {
        if (hash_.valid())
            return;
        auto f = QFileDialog::getOpenFileName(this, "选择源文件");
        if (f.isEmpty())
            return;
        file_->setText(f);
        auto path = filePath(file_);
        hash_ = std::async(std::launch::async, [path] { return describe_object(path, "file"); });
        status_->setText("正在计算文件摘要");
    });
    action(start_, [this] {
        TransferRequest req;
        req.object = ObjectDescriptor::parse(Json::parse(descriptor_->toPlainText().toStdString()));
        req.authorization_reference = authorization_->text().trimmed().toStdString();
        req.manifest = filePath(manifest_);
        if (role_->currentIndex() == 0)
            req.source_file = filePath(file_);
        else {
            bool ok = false;
            auto id = incoming_->text().trimmed().toULongLong(&ok);
            if (!ok)
                throw std::invalid_argument("需要发送端分配的 Stream ID");
            req.incoming_stream = id;
        }
        if (!checkpoint_->text().trimmed().isEmpty())
            req.recovery = [p = filePath(checkpoint_)] { return query_receiver_checkpoint(p); };
        paused_ = role_->currentIndex() == 0 && prepare_->isChecked();
        req.start_paused = paused_;
        presenter_.start(service_->currentData().toUInt(), std::move(req));

        status_->setText("正在装配对象传输");
    });
    action(pause_, [this] {
        presenter_.pause(!paused_);
        paused_ = !paused_;
        refresh();
    });
    action(cancel_, [this] {
        presenter_.cancel();
        refresh();
    });
    action(save_, [this] {
        if (export_.valid())
            return;
        auto f = QFileDialog::getSaveFileName(this, "导出到新文件");
        if (f.isEmpty())
            return;
        export_ = std::async(std::launch::async,
                             [db = filePath(manifest_), out = QFileInfo(f).filesystemFilePath()] {
                                 export_verified_object(db, out);
                             });
    });
    connect(role_, &QComboBox::currentIndexChanged, this, [this] { controls(); });
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        try {
            if (presenter_.pending()) {
                presenter_.poll();
                controls();
            }
            if (hash_.valid() &&
                hash_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                descriptor_->setPlainText(QString::fromStdString(hash_.get().json().dump()));
                status_->setText("摘要已就绪");
            }
            if (export_.valid() &&
                export_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                export_.get();
                status_->setText("对象已导出");
            }
            if (isVisible() && presenter_.tracking())
                refresh();
        } catch (const std::exception& e) {
            status_->setText(QString::fromUtf8(e.what()));
            controls();
        }
    });
    timer->start(100);
    projectChanged();
}
void StreamWorkspace::projectChanged() {
    presenter_.close();
    service_->clear();
    for (auto& s : deployment_.services)
        if (s.kind == "STREAM")
            service_->addItem(QString::fromStdString(s.name), s.id);
    progress_->setValue(0);
    progress_label_->clear();
    for (auto* bar : evidence_) {
        bar->setValue(0);
        bar->setFormat(tr("Unknown"));
    }
    detail_->clear();
    status_->setText(service_->count() ? "" : "工程中尚未声明 Stream 服务");
    controls();
}
void StreamWorkspace::controls() {
    bool open = presenter_.connected(), rx = role_->currentIndex() == 1;
    service_->setEnabled(!open);
    role_->setEnabled(!open);
    port_->setEnabled(!open);
    isolation_->setEnabled(!open);
    prepare_->setEnabled(!rx);
    file_->setEnabled(!rx);
    incoming_->setEnabled(rx);
    connect_->setEnabled(service_->count() > 0 && !presenter_.pending());
    connect_->setText(open ? "关闭参与会话" : "打开参与会话");
    start_->setEnabled(open && !presenter_.pending());
    pause_->setEnabled(presenter_.tracking());
    pause_->setText(paused_ ? "继续" : "暂停");
    cancel_->setEnabled(presenter_.tracking());
}
void StreamWorkspace::refresh() {
    auto r = presenter_.snapshot();
    auto n = r.incoming ? r.durable : r.peer_confirmed;
    progress_label_->setText(QString("%1  ·  %2 / %3 B  ·  Stream %4")
                                 .arg(r.incoming ? "本地持久化" : "对端确认")
                                 .arg(n ? QString::number(*n) : QStringLiteral("—"))
                                 .arg(r.total)
                                 .arg(r.stream));
    progress_->setValue(r.total ? int(uint64_t(n.value_or(0)) * 1000 / r.total)
                                : (r.state == "finished" ? 1000 : 0));
    std::array<std::optional<uint32_t>, 4> offsets{
        r.incoming ? std::nullopt : std::optional(r.source_read),
        r.incoming ? std::nullopt : std::optional(r.locally_queued), r.peer_confirmed, r.durable};
    for (size_t i = 0; i < offsets.size(); ++i) {
        auto n = offsets[i];
        evidence_[i]->setValue(n && r.total ? int(uint64_t(*n) * 1000 / r.total) : 0);
        evidence_[i]->setFormat(n ? tr("%1 / %2 B").arg(*n).arg(r.total) : tr("Unknown"));
    }
    auto detail = QString::fromStdString(r.json().dump(2));
    if (detail_->toPlainText() != detail)
        detail_->setPlainText(detail);
    if (!r.error.empty())
        status_->setText(QString::fromStdString(r.error));
}
} // namespace ui
