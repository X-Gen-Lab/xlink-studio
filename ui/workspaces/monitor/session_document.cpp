#include "session_document.hpp"

namespace ui {
SessionDocument::SessionDocument(InputView input, MonitorDocument type) : input_(std::move(input)) {
    setProperty("session", qs(input_.id));
    setProperty("deployment", qs(content_digest(input_.deployment->document)));
    auto* layout = new QVBoxLayout(this);
    state_ = new QLabel;
    layout->addWidget(state_);
    if (type == MonitorDocument::Traffic) {
        auto* filter = new QLineEdit;
        filter->setPlaceholderText(tr("Traffic filter"));
        auto* error = new QLabel;
        error->hide();
        auto* table = new QTableView;
        auto* proxy = new TrafficFilter(traffic_, table);
        proxy->project(input_.deployment.get());
        proxy->setSourceModel(&traffic_);
        table->setModel(proxy);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->horizontalHeader()->setStretchLastSection(true);
        connect(filter, &QLineEdit::textChanged, this, [=](const QString& text) {
            try {
                proxy->expression(text.toStdString());
                error->hide();
            } catch (const std::exception& e) {
                error->setText(QString::fromUtf8(e.what()));
                error->show();
            }
        });
        auto* record = new QPlainTextEdit;
        record->setReadOnly(true);
        connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
                [=, this](const QModelIndex& current) {
                    auto row = proxy->mapToSource(current);
                    if (!row.isValid()) {
                        record->clear();
                        return;
                    }
                    auto snapshot = traffic_.at(row.row()).json();
                    snapshot["session"] = input_.id;
                    snapshot["deployment"] = property("deployment").toString().toStdString();
                    record->setPlainText(qs(snapshot.dump(2)));
                    if (inspectRecord)
                        inspectRecord(snapshot);
                });
        layout->addWidget(filter);
        layout->addWidget(error);
        auto* split = new QSplitter(Qt::Vertical);
        split->addWidget(table);
        split->addWidget(record);
        layout->addWidget(split);
    } else {
        auto* fields = new QComboBox;
        auto* freeze = new QCheckBox(tr("Freeze display"));
        scope_ = new Scope;
        for (const auto& binding : input_.deployment->bindings) {
            auto* schema = input_.deployment->schema(input_.deployment->flow(binding.flow));
            if (!schema)
                continue;
            for (const auto& field : schema->fields)
                fields->addItem(QString("%1 / %2 / %3")
                                    .arg(binding.interface)
                                    .arg(binding.flow)
                                    .arg(qs(field.name)),
                                QVariantList{binding.interface, binding.flow, qs(field.name)});
        }
        auto select = [=, this] {
            auto id = fields->currentData().toList();
            if (id.size() == 3)
                scope_->select(id[0].toUInt(), id[1].toUInt(), id[2].toString().toStdString(),
                               &signals_);
        };
        connect(fields, &QComboBox::currentIndexChanged, this, select);
        connect(freeze, &QCheckBox::toggled, scope_, &Scope::freeze);
        scope_->onCursor = [this](uint64_t us) { scope_->setCursor(us); };
        select();
        layout->addWidget(fields);
        layout->addWidget(freeze);
        layout->addWidget(scope_, 1);
    }
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { refresh(); });
    timer->start(33);
    refresh();
}
void SessionDocument::refresh() {
    auto batch = input_.worker->read(cursor_, 512);
    missed_ += batch.missed;
    if (scope_) {
        if (batch.missed) {
            signals_.gap();
            scope_->gap();
        }
        for (const auto& row : batch.rows) {
            signals_.append(*row);
            scope_->append(*row);
        }
        if (!batch.rows.empty())
            scope_->update();
    } else {
        std::deque<Observation> rows;
        for (const auto& row : batch.rows)
            rows.push_back(*row);
        traffic_.append(rows);
    }
    state_->setText(tr("%1 · %2 · %3 observations · %4 missed by this view")
                        .arg(qs(input_.id), input_.worker->running  ? tr("Running")
                                            : input_.worker->failed ? tr("Faulted")
                                                                    : tr("Closed"))
                        .arg(cursor_ - missed_)
                        .arg(missed_));
}
} // namespace ui
