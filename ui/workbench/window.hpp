#pragma once
#include "../application/application.hpp"
#include "../application/record_query.hpp"
#include "../network.hpp"
#include "../streams.hpp"
#include "../traffic.hpp"
#include "../transactions.hpp"
#include "../workspaces/monitor/traffic_filter.hpp"
#include "../workspaces/project/editor.hpp"
#include "studio/application/input_runner.hpp"
#include "workbench.hpp"
#include <QtWidgets>
#include <set>

namespace ui {
using namespace studio;
class MainWindow final : public QMainWindow {
    ProjectService project_service_;
    const Deployment& project_ = project_service_.current();
    bool closing_{}, writable_context_{true};
    TransactionWorkspace* transactions_{};
    StreamWorkspace* streams_{};
    NetworkInspector* network_inspector_{};
    std::shared_ptr<SessionCatalog> sessions_ = std::make_shared<SessionCatalog>();
    std::shared_ptr<InputRunner> runner_ = std::make_shared<InputRunner>();
    std::string current_input_;
    QTreeWidget* session_list_{};
    Path replay_;
    ParticipantConnection participant_{sessions_};
    std::optional<ConnectionChoice> connected_;
    void showParticipant();
    QPushButton *raw_send_{}, *publish_{};
    QLabel* sample_status_{};
    void connectionDialog();
    void applyConnection(const ConnectionChoice&);
    std::optional<ConnectionChoice> pending_connection_;
    void releaseRaw();
    void setInputMode(bool writable);

    uint64_t last_omitted_{}, driver_gaps_{}, protocol_gaps_{};
    Traffic traffic_;
    SignalStore signal_store_;
    Deployment viewed_ = project_;
    TrafficFilter* filter_{};
    Path viewed_archive_;
    RecordQuery lookup_;
    void pollLookup();
    void renderBytes(const Frame&, int, int);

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
    QTabWidget* network_tabs_{};
    QLabel* project_label_{};
    QTreeWidget *network_{}, *device_{}, *fields_{};
    ProjectEditor* editor_{};
    QPlainTextEdit *schema_{}, *console_output_{};
    QTextBrowser* bytes_{};
    QComboBox *signal_{}, *fault_{}, *rate_{};
    QSpinBox *seed_{}, *count_{}, *seek_{};
    QLineEdit *can_{}, *data_{};
    QCheckBox *fd_{}, *freeze_{};
    WorkspaceContext context_;
    Workbench workbench_{*this, context_};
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
            workbench_.problem(qs(e.what()));
        }
    }
    QVBoxLayout* page(QString id, QString title);
    void projection(const Deployment& d);
    void launch(std::string source, Deployment d, Simulation sim = {}, uint64_t seek = 0,
                std::optional<InterfaceId> binding = {});
    void start_sim();
    void showInput(const InputView&);
    void open_replay();
    void show_bytes(uint64_t id, int start = -1, int length = 0);
    void select(int row);
    void drain();

  public:
    void closeEvent(QCloseEvent* e) override;
    bool shell_test() {
        return workbench_.exercise();
    }
    MainWindow();
    void openProject(const Path&);
    bool saveNetworkImage(const Path&, QString);
    bool measureInteraction(const Path&, QString);
    bool multi_interface_self_test(const Path& project);
    bool self_test();
};
} // namespace ui
