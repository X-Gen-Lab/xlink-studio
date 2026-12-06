#pragma once
#include "studio/host.hpp"
#include <QtWidgets>
namespace ui {
class ProjectEditor final : public QWidget {
    QComboBox* schemas_;
    QStandardItemModel* fields_;
    QPlainTextEdit *source_, *layout_, *changes_;
    QLabel* status_;
    studio::Json draft_, base_;
    bool syncing_{};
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
