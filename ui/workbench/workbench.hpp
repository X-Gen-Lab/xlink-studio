#pragma once
#include "../application/context.hpp"
#include "actions.hpp"
#include "documents.hpp"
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
    QPlainTextEdit* details_;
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
    void project(const studio::Deployment&);
    void inspect(QString subject, QString evidence, QString text);
    void notify(QString);
    void freezeHandler(std::function<void()>);
    void finish();
    void save();
    bool exercise();
    QMenu* fileMenu() {
        return file_;
    }
};
} // namespace ui
