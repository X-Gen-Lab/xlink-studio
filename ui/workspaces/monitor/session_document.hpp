#pragma once
#include "studio/application/session_catalog.hpp"
#include "traffic_filter.hpp"
#include <QtWidgets>

namespace ui {
// A session document retains its read-only view even after the input stops.
enum class MonitorDocument { Traffic, Scope };
class SessionDocument final : public QWidget {
    studio::InputView input_;
    uint64_t cursor_{}, missed_{};
    Traffic traffic_;
    studio::SignalStore signals_;
    Scope* scope_{};
    QLabel* state_;
    void refresh();

  public:
    SessionDocument(studio::InputView, MonitorDocument);
    std::function<void(const studio::Json&)> inspectRecord;
};
} // namespace ui
