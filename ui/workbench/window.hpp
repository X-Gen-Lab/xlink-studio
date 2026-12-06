#pragma once
#include "../network.hpp"
#include "../runner.hpp"
#include "../streams.hpp"
#include "../traffic.hpp"
#include "../transactions.hpp"
#include "workbench.hpp"
#include <QtWidgets>
#include <set>

namespace ui {
using namespace studio;
class MainWindow final : public QMainWindow {
    Deployment project_ = Deployment::example();
    bool explicit_project_{};
    TransactionWorkspace* transactions_{};
    StreamWorkspace* streams_{};
    NetworkInspector* network_inspector_{};
    Runner runner_;
    Path capture_, replay_;
    Traffic traffic_;
    Scope* scope_{};
    QGridLayout* charts_{};
    std::vector<Scope*> pinned_;
    void buildToolbar();
    void buildNetwork();
    void buildConsole();
    void buildTraffic();
    void buildScope();
    void buildDevices();
    void buildProject();
    void buildLab();
    void buildSessions();
    void buildServices();
    void clear_charts();
    void bind_chart(Scope* chart);
    QTableView* table_{};
    QTreeWidget* topology_{};
    QTreeWidget *network_{}, *device_{}, *fields_{};
    QPlainTextEdit *schema_{}, *console_output_{};
    QTextBrowser* bytes_{};
    QComboBox *signal_{}, *fault_{}, *rate_{};
    QSpinBox *seed_{}, *count_{}, *seek_{};
    QLineEdit *can_{}, *data_{};
    QCheckBox *fd_{}, *freeze_{};
    Workbench workbench_{*this};
    QLabel *status_{}, *connection_{}, *counters_{};
    QTimer timer_;
    Json selected_;
    std::string source_;
    std::map<std::string, QTreeWidgetItem*> device_rows_;
    static Path path(QString s);
    static QTreeWidget* tree(QStringList headings);
    template <class F> QPushButton* button(QString text, F fn) {
        auto b = new QPushButton(text);
        connect(b, &QPushButton::clicked, this, [this, fn] { guard(fn); });
        return b;
    }
    template <class F> void guard(F fn) {
        try {
            fn();
        } catch (const std::exception& e) {
            status_->setText(qs(e.what()));
            workbench_.notify(qs(e.what()));
        }
    }
    QVBoxLayout* page(QString id, QString title);
    void projection(const Deployment& d);
    void launch(std::string source, Deployment d, Simulation sim = {}, uint64_t seek = 0);
    void start_sim();
    void open_replay();
    void show_bytes(uint64_t id, int start = -1, int length = 0);
    void select(int row);
    void drain();

  public:
    void closeEvent(QCloseEvent* e) override {
        workbench_.save();
        QMainWindow::closeEvent(e);
    }
    bool shell_test() {
        return workbench_.exercise();
    }
    MainWindow();
    bool multi_interface_self_test(const Path& project);
    bool self_test();
};
} // namespace ui
