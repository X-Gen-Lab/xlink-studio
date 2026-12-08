#include "../../workbench/window.hpp"
#include "default.hpp"
#include "studio/services/lab.hpp"
namespace ui {
void MainWindow::buildLab() {
    auto lab = page("lab", tr("Deterministic simulation"));
    auto labform = new QFormLayout;
    count_ = new QSpinBox;
    count_->setRange(1, 10000000);
    count_->setValue(1000);
    seed_ = new QSpinBox;
    seed_->setRange(0, INT_MAX);
    seed_->setValue(1);
    fault_ = new QComboBox;
    fault_->addItems({"none", "duplicate", "drop-last", "delay", "corrupt"});
    labform->addRow(QObject::tr("Sample count"), count_);
    labform->addRow(QObject::tr("Random seed"), seed_);
    labform->addRow(QObject::tr("Fault"), fault_);
    lab->addLayout(labform);
    lab->addWidget(button(QObject::tr("Run simulation"), [&] { start_sim(); }));
    lab->addWidget(button(QObject::tr("Flow timing budget…"), [&] {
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
    auto* run = new QPushButton(tr("Run test plan…"));
    auto* report = new QPlainTextEdit;
    report->setReadOnly(true);
    lab->addWidget(run);
    lab->addWidget(report);
    auto result = std::make_shared<std::future<Json>>();
    auto revision = std::make_shared<uint64_t>();
    connect(run, &QPushButton::clicked, this, [=, this] {
        auto plan =
            QFileDialog::getOpenFileName(this, tr("Virtual test plan"), {}, "JSON (*.json)");
        if (plan.isEmpty())
            return;
        auto dest = QFileDialog::getSaveFileName(this, tr("New result directory"));
        if (dest.isEmpty())
            return;
        *revision = context_.revision();
        run->setEnabled(false);
        report->setPlainText(tr("Running…"));
        *result = std::async(std::launch::async, [d = project_, p = path(plan), out = path(dest)] {
            return execute_lab(d, read_json(p), out);
        });
    });
    auto* timer = new QTimer(report);
    connect(timer, &QTimer::timeout, this, [=, this] {
        if (!result->valid() ||
            result->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        try {
            auto value = result->get();
            if (*revision == context_.revision())
                report->setPlainText(qs(value.dump(2)));
        } catch (const std::exception& e) {
            if (*revision == context_.revision())
                report->setPlainText(qs(e.what()));
        }
        run->setEnabled(true);
    });
    connect(&context_, &WorkspaceContext::scopeChanged, report, &QPlainTextEdit::clear);
    timer->start(120);
}

} // namespace ui
