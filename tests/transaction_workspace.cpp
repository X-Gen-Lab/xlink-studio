#include "../ui/transactions.hpp"
#include <QtWidgets>
#include <iostream>
using namespace studio;
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        if (argc != 2)
            return 1;
        auto d = Deployment::load(argv[1]);
        QTemporaryDir tmp;
        if (!tmp.isValid())
            return 1;
        std::unique_ptr<ITransportPort> peer;
        ui::TransactionWorkspace workspace(
            d, std::make_shared<studio::SessionCatalog>([&](const PortConfig& port) {
                PortConfig other{"virtual-peer", port.ingress, PortMode::Participant,
                                 NodeIdentity::from(d.service(100).target)};
                auto pair = make_virtual_can_pair(port, other, 128);
                peer = std::move(pair.second);
                return std::move(pair.first);
            }),
            QFileInfo(tmp.filePath("epochs.sqlite")).filesystemFilePath());
        workspace.show();
        auto* connect = workspace.findChild<QPushButton*>("connect");
        auto* submit = workspace.findChild<QPushButton*>("submit");
        auto* table = workspace.findChild<QTableView*>();
        auto* model = table->model();
        if (submit->isEnabled() || model->rowCount())
            return 2;
        workspace.findChild<QLineEdit*>("port")->setText("isolated-qt-test");
        workspace.findChild<QLineEdit*>("reference")->setText("fresh virtual bus");
        workspace.findChild<QSpinBox*>("timeout")->setValue(350);
        connect->click();
        if (!submit->isEnabled())
            return 3;
        auto* input = workspace.findChild<QLineEdit*>(
            "request." +
            QString::fromStdString(d.schema(d.service(100).request_schema).fields.front().name));
        if (!input)
            return 7;
        input->setText("999999999999");
        if (submit->isEnabled())
            return 8;
        input->setText("0");
        if (!submit->isEnabled())
            return 9;
        submit->click();
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 4000 && model->index(0, 2).data().toString() != "timeout") {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        if (model->rowCount() != 1 || model->index(0, 3).data().toString() != "unknown" ||
            model->index(0, 2).data().toString() != "timeout")
            return 4;
        workspace.findChild<QSpinBox*>("timeout")->setValue(3000);
        submit->click();
        connect->click();
        t.restart();
        while (t.elapsed() < 4000 && model->index(1, 2).data().toString() != "cancelled") {
            app.processEvents();
            QThread::msleep(5);
        }
        return !submit->isEnabled() && model->index(1, 2).data().toString() == "cancelled" ? 0 : 5;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 6;
    }
}
