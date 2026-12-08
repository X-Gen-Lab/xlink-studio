#pragma once
#include "../application/context.hpp"
#include "actions.hpp"
#include "documents.hpp"
#include "inspector.hpp"
#include "studio/host.hpp"
#include <QtWidgets>
namespace ui {
class Workbench final {
    QMainWindow& window_;
    WorkspaceContext& context_;
    void locate();
    Documents* docs_;
    QToolBar* activity_;
    QDockWidget *explorer_, *inspector_, *bottom_;
    QTreeView* tree_;
    QStandardItemModel* objects_;
    Inspector* inspection_;
    QListWidget* problems_;
    QTabWidget* bottom_tabs_;
    QListWidget* log_;
    QLineEdit* search_;
    QSortFilterProxyModel* filtered_;
    QActionGroup* areas_;
    QAction* freeze_{};
    QMenu *file_, *view_;
    QSettings settings_;
    QString active_, revision_;
    studio::Json project_;
    bool restoring_{};
    void populate();
    void activate(const QString&, bool openDefault);
    QDockWidget* dock(QString, QString, Qt::DockWidgetArea, QWidget*);
    void preset(int index);

  public:
    ActionRegistry commands;
    explicit Workbench(QMainWindow&, WorkspaceContext&);
    ~Workbench();
    void add(QString id, QWidget* widget);
    void open(QString id);
    void openScoped(const QString& id, QString title, std::function<QWidget*()> create) {
        docs_->openScoped(id, std::move(title), std::move(create));
    }
    void closeScoped() {
        docs_->closeScoped();
    }
    void project(const studio::Deployment&);
    void inspect(QString subject, QString evidence, QString text);
    void inspect(InspectorKind kind, QString subject, QString evidence, const studio::Json& value) {
        inspection_->showValue(kind, std::move(subject), std::move(evidence), value);
    }
    void notify(QString);
    void problem(QString);
    void operationPanel(QWidget* view);
    void freezeHandler(std::function<void()>);
    void finish();
    void save();
    bool exercise();
    QMenu* fileMenu() {
        return file_;
    }
};
} // namespace ui
