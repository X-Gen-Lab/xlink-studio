#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildConsole() {
    auto console = page("console", tr("Frame console"));
    auto form = new QFormLayout;
    can_ = new QLineEdit("0x08000123");
    data_ = new QLineEdit("0403020185ff2d00");
    fd_ = new QCheckBox("CAN FD");
    form->addRow(QObject::tr("Extended CAN ID"), can_);
    form->addRow(QObject::tr("Payload (HEX)"), data_);
    form->addRow(fd_);
    console->addLayout(form);
    auto makeframe = [this] {
        Frame f;
        f.id = 1;
        f.can = number(can_->text().toStdString());
        auto b = unhex(data_->text().trimmed().toStdString());
        if (f.can > 0x1fffffff || b.size() > f.data.size() || (!fd_->isChecked() && b.size() > 8))
            throw std::invalid_argument("无效 CAN 帧");
        f.size = b.size();
        f.dlc = dlc_for_size(b.size());
        if (fd_->isChecked())
            f.flags |= FD;
        std::copy(b.begin(), b.end(), f.data.begin());
        return f;
    };
    console->addWidget(button(QObject::tr("Decode in isolated session"), [=, this] {
        Engine e(project_);
        console_output_->setPlainText(qs(e.ingest(makeframe()).json().dump(2)));
    }));
    raw_send_ = button(tr("Send on authorized connection…"), [this, makeframe] {
        if (!participant_.id())
            throw std::runtime_error("No active raw grant");
        const auto issuing = participant_.id();
        auto f = makeframe();
        if (QMessageBox::question(
                this, tr("Send frame"),
                connection_->text() + "   " + can_->text() + "   " + data_->text(),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        if (!writable_context_ || issuing != participant_.id())
            throw std::runtime_error("Connection changed during confirmation");
        auto result = participant_.send(f);
        console_output_->setPlainText(
            result.status == SubmitStatus::DriverAccepted ? tr("Driver accepted")
            : result.status == SubmitStatus::Busy         ? tr("Driver busy")
                                                          : tr("Frame not accepted"));
    });
    raw_send_->setEnabled(false);
    console->addWidget(raw_send_);
    console->addWidget(button(tr("Connection manager…"), [this] { connectionDialog(); }));

    console_output_ = new QPlainTextEdit;
    console_output_->setReadOnly(true);
    console->addWidget(console_output_);
}

void MainWindow::buildServices() {
    transactions_ = new TransactionWorkspace(project_, sessions_);
    page("transactions", tr("Transactions"))->addWidget(transactions_);
    auto* publisher = page("publisher", tr("SAMPLE publisher"));
    auto* form = new QFormLayout;
    publisher->addLayout(form);
    auto* data = new QLineEdit;
    auto* count = new QSpinBox;
    auto* period = new QSpinBox;
    auto* sequence = new QSpinBox;
    auto* residence = new QSpinBox;
    residence->setRange(1, INT_MAX);
    residence->setValue(100000);
    auto* lifetime = new QSpinBox;
    lifetime->setRange(1, INT_MAX);
    lifetime->setValue(500000);
    count->setRange(1, 10000);
    period->setRange(1, 10000000);
    period->setValue(10000);
    sequence->setRange(0, INT_MAX);
    form->addRow(tr("Payload (HEX)"), data);
    form->addRow(tr("First sequence"), sequence);
    form->addRow(tr("Count"), count);
    form->addRow(tr("Period (µs)"), period);
    form->addRow(tr("Declared path residence bound (µs)"), residence);
    form->addRow(tr("Local lifetime (µs)"), lifetime);
    publisher->addWidget(button(tr("Connection manager…"), [this] { connectionDialog(); }));
    publish_ = button(tr("Publish…"), [=, this] {
        if (!participant_.sample() || !participant_.id() || participant_.publishing())
            return;
        const auto issuing = participant_.id();
        auto payload = unhex(data->text().toStdString(), 4096);
        auto text = tr("Flow %1 · %2 messages · %3 µs · %4")
                        .arg(*participant_.sample())
                        .arg(count->value())
                        .arg(period->value())
                        .arg(data->text());
        if (QMessageBox::question(this, tr("Publish SAMPLE"), text,
                                  QMessageBox::Yes | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        if (!writable_context_ || issuing != participant_.id())
            throw std::runtime_error("Connection changed during confirmation");
        SamplePublication request{*participant_.sample(), uint32_t(sequence->value()),
                                  uint32_t(count->value()), uint32_t(period->value())};
        request.residence_us = uint32_t(residence->value());
        request.lifetime_us = uint32_t(lifetime->value());
        request.payload = std::move(payload);
        participant_.publish(std::move(request));
        publish_->setEnabled(false);
    });
    publish_->setEnabled(false);
    publisher->addWidget(publish_);
    sample_status_ = new QLabel(tr("Select a Participant SAMPLE connection."));
    publisher->addWidget(sample_status_);
    publisher->addStretch();
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (!participant_.publishing())
            return;
        guard([this] {
            if (auto summary = participant_.pollPublication())
                sample_status_->setText(tr("Driver accepted %1 · locally released %2 · %3")
                                            .arg(summary->driver_accepted)
                                            .arg(summary->locally_released)
                                            .arg(qs(summary->error.value_or(""))));
        });
        if (!participant_.publishing())
            setInputMode(writable_context_);
    });
    timer->start(100);
    auto* operations = page("operations", tr("Operation history"));
    auto* list = new QTreeWidget;
    list->setHeaderLabels(
        {tr("Session"), tr("Kind"), tr("ID"), tr("Local state"), tr("Remote result")});
    operations->addWidget(list);
    auto* detail = new QPlainTextEdit;
    detail->setReadOnly(true);
    operations->addWidget(detail);
    connect(list, &QTreeWidget::currentItemChanged, this, [=, this](QTreeWidgetItem* item) {
        auto text = item ? item->data(0, Qt::UserRole).toString() : QString();
        detail->setPlainText(text);
        if (item) {
            auto value = Json::parse(text.toStdString());
            workbench_.inspect(InspectorKind::Operation, item->text(1) + " " + item->text(2),
                               tr("Operation history"), value);
        }
    });
    auto* panel = new QTreeView;
    panel->setModel(list->model());
    panel->setSelectionModel(list->selectionModel());
    panel->setEditTriggers(QAbstractItemView::NoEditTriggers);
    workbench_.operationPanel(panel);
    auto refreshOperations = [=, this] {
        auto rows = sessions_->operations();
        if (list->property("snapshot").toByteArray() == QByteArray::fromStdString(rows.dump()))
            return;
        list->setProperty("snapshot", QByteArray::fromStdString(rows.dump()));
        list->clear();
        for (const auto& row : rows) {
            auto* item = new QTreeWidgetItem(list, {qs(row.at("session").dump()),
                                                    qs(row.at("kind")), qs(row.at("id").dump()),
                                                    qs(row.at("state")), qs(row.at("remote"))});
            item->setData(0, Qt::UserRole, qs(row.dump(2)));
        }
    };
    operations->addWidget(button(tr("Refresh operations"), refreshOperations));
    auto* historyTimer = new QTimer(panel);
    connect(historyTimer, &QTimer::timeout, this, [=, this] {
        if (panel->isVisible() || list->isVisible())
            guard(refreshOperations);
    });
    historyTimer->start(1000);
    streams_ = new StreamWorkspace(project_, sessions_);
    page("streams", tr("Object transfers"))->addWidget(streams_);
}

} // namespace ui
