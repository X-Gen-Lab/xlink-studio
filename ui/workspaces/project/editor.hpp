#pragma once
#include "studio/host.hpp"
#include <QtWidgets>
namespace ui {
class ProjectEditor final : public QWidget {
    QComboBox* schemas_;
    QTreeView* resources_;
    QStandardItemModel* objects_;
    void rebuildResources();
    void editResource(const QModelIndex&, const QPoint&);
    QStandardItemModel* fields_;
    QPlainTextEdit *source_, *layout_, *changes_;
    QLabel* status_;
    studio::Json draft_, base_;
    bool syncing_{};
    QPlainTextEdit* sdk_report_{};
    QPushButton *add_field_{}, *remove_field_{};
    void refresh(int preferred = -1);
    void reflect();
    void writeSource();

  public:
    explicit ProjectEditor(QWidget* parent = nullptr);
    void load(const studio::Deployment&);
    QPlainTextEdit* source() const {
        return source_;
    }
};
void addGeneratorAction(QWidget* parent, QVBoxLayout* tools);
} // namespace ui
