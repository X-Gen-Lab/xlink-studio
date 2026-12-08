#pragma once
#include "studio/host.hpp"
#include <QTabWidget>
class QPlainTextEdit;
class QTreeWidget;

namespace ui {
enum class InspectorKind { General, Node, Flow, Record, Operation };

// Each presentation reads the original Host value. No protocol state lives in the dock.
class Inspector final : public QTabWidget {
    QTreeWidget* properties_;
    QPlainTextEdit* details_;

  public:
    Inspector();
    void showValue(InspectorKind, QString subject, QString evidence, const studio::Json&,
                   QString detail = {});
};
} // namespace ui
