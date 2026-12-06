#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildConsole() {
    auto console = page("console", tr("通信控制台"));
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
    raw_send_ = button(tr("Send on authorized connection…"), [this, makeframe] {
        if (!raw_session_)
            throw std::runtime_error("No active raw grant");
        auto f = makeframe();
        if (QMessageBox::question(
                this, tr("Send frame"),
                connection_->text() + "   " + can_->text() + "   " + data_->text(),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        auto result = sessions_->host().submitRaw(raw_session_, raw_interface_, f,
                                                  transaction_now() + 100000);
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
    page("transactions", tr("Transactions · 事务"))->addWidget(transactions_);
    streams_ = new StreamWorkspace(project_, sessions_);
    page("streams", tr("Streams · 对象传输"))->addWidget(streams_);
}

} // namespace ui
