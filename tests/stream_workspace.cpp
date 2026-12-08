#include "../ui/streams.hpp"
#include <QtWidgets>
#include <fstream>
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
        auto root = QFileInfo(tmp.path()).filesystemFilePath();
        auto file = root / "object";
        std::ofstream(file) << "test";
        std::unique_ptr<ITransportPort> other;
        ui::StreamWorkspace w(d, std::make_shared<studio::SessionCatalog>([&](const PortConfig& p) {
                                  auto pair = make_virtual_can_pair(
                                      p,
                                      {"peer", p.ingress, PortMode::Participant,
                                       NodeIdentity::from(d.service(200).target)},
                                      256);
                                  other = std::move(pair.second);
                                  return std::move(pair.first);
                              }),
                              root / "epochs.db");
        w.show();
        auto line = [&](const char* name, QString text) {
            w.findChild<QLineEdit*>(name)->setText(text);
        };
        auto* start = w.findChild<QPushButton*>("streamStart");
        if (start->isEnabled())
            return 2;
        line("streamPort", "fresh-ui-test");
        line("isolation", "isolated virtual link");
        line("authorization", "test-log");
        line("sourceFile", QString::fromStdString(file.string()));
        line("manifest", tmp.filePath("manifest.db"));
        w.findChild<QPlainTextEdit*>("descriptor")
            ->setPlainText(QString::fromStdString(describe_object(file, "test").json().dump()));
        w.findChild<QPushButton*>("streamConnect")->click();
        if (!start->isEnabled())
            return 3;
        w.findChild<QCheckBox*>("prepareOnly")->setChecked(false);
        start->click();
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 6000) {
            app.processEvents();
            for (auto* text : w.findChildren<QPlainTextEdit*>()) {
                auto str = text->toPlainText();
                if (str.contains("\"state\": \"stopped\"") &&
                    str.contains("\"fin_ack_received\": false") &&
                    str.contains("\"peer_confirmed\": null"))
                    return 0;
            }
            QThread::msleep(10);
        }
        return 4;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 5;
    }
}
