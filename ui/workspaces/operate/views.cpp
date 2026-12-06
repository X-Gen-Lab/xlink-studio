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
#if defined(STUDIO_SOCKETCAN) || defined(STUDIO_QT_IO)
    console->addWidget(button("向指定接口发送一帧…", [=, this] {
        auto f = makeframe();
        bool ok = false;
        auto iface =
            QInputDialog::getText(this, "Participant", "目标 CAN 接口", QLineEdit::Normal, "", &ok);
        if (!ok || iface.isEmpty())
            return;
        if (QMessageBox::question(
                this, "确认发送", iface + "   ID " + can_->text() + "   " + data_->text(),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
            auto result = submit_one(iface.toStdString(), f);
            console_output_->setPlainText(qs(result));
        }
    }));
#endif
    console_output_ = new QPlainTextEdit;
    console_output_->setReadOnly(true);
    console->addWidget(console_output_);
}

void MainWindow::buildServices() {
    transactions_ = new TransactionWorkspace(project_);
    page("transactions", tr("Transactions · 事务"))->addWidget(transactions_);
    streams_ = new StreamWorkspace(project_);
    page("streams", tr("Streams · 对象传输"))->addWidget(streams_);
}

} // namespace ui
