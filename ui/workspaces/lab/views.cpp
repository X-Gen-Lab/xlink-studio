#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildLab() {
    auto lab = page("lab", tr("确定性仿真"));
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
}

} // namespace ui
