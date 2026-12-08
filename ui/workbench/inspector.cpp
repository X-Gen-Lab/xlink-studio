#include "inspector.hpp"
#include <QCoreApplication>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <array>
#include <span>

namespace ui {
namespace {
struct Field {
    const char* label;
    const char* path;
};
constexpr Field node[] = {{"Domain", "/domain"},         {"Node ID", "/id"},
                          {"Generation", "/generation"}, {"Runtime", "/runtime"},
                          {"Device", "/device"},         {"Endpoints", "/endpoints"}};
constexpr Field flow[] = {{"Flow", "/id"},       {"Kind", "/kind"},
                          {"Source", "/source"}, {"Destination", "/destination"},
                          {"Schema", "/schema"}, {"Protection requirements", "/requires"}};
constexpr Field frame[] = {{"Session", "/session"},
                           {"Deployment fingerprint", "/deployment"},
                           {"Record", "/record"},
                           {"Interface", "/interface"},
                           {"Link generation", "/link_generation"},
                           {"Direction", "/direction"},
                           {"Capture time (µs)", "/time_us"},
                           {"Media", "/media"},
                           {"CAN ID", "/can_id"},
                           {"Decode state", "/state"},
                           {"Flow", "/detail/flow"},
                           {"Evidence origin", "/evidence/origin"},
                           {"Raw records", "/evidence/raw_records"}};
constexpr Field operation[] = {{"Session", "/session"},
                               {"Deployment fingerprint", "/deployment"},
                               {"Kind", "/kind"},
                               {"Operation ID", "/id"},
                               {"Local state", "/state"},
                               {"Remote result", "/remote"},
                               {"Deadline (µs)", "/deadline_us"},
                               {"Evidence origins", "/evidence_origins"}};
struct Layout {
    InspectorKind kind;
    std::span<const Field> fields;
};
constexpr std::array layouts{Layout{InspectorKind::Node, node}, Layout{InspectorKind::Flow, flow},
                             Layout{InspectorKind::Record, frame},
                             Layout{InspectorKind::Operation, operation}};
QString label(const char* text) {
    return QCoreApplication::translate("Studio", text);
}
QString fieldText(const studio::Json& value) {
    if (value.is_null())
        return label("Unknown");
    return QString::fromStdString(value.is_string() ? value.get<std::string>() : value.dump());
}
} // namespace

Inspector::Inspector() {
    properties_ = new QTreeWidget;
    properties_->setObjectName("inspectorProperties");
    properties_->setHeaderLabels({label("Property"), label("Value")});
    details_ = new QPlainTextEdit;
    details_->setReadOnly(true);
    addTab(properties_, label("Properties"));
    addTab(details_, label("Details"));
}

void Inspector::showValue(InspectorKind kind, QString subject, QString evidence,
                          const studio::Json& value, QString detail) {
    if (detail.isEmpty() && !value.is_null())
        detail = QString::fromStdString(value.dump(2));
    details_->setPlainText(subject + "\n" + evidence + "\n\n" + detail);
    properties_->clear();
    auto row = [this](QString key, QString text) { new QTreeWidgetItem(properties_, {key, text}); };
    row(label("Subject"), subject);
    row(label("Evidence"), evidence);
    for (const auto& layout : layouts) {
        if (layout.kind != kind)
            continue;
        for (const auto& field : layout.fields) {
            studio::Json::json_pointer pointer(field.path);
            if (value.contains(pointer))
                row(label(field.label), fieldText(value.at(pointer)));
        }
        if (kind == InspectorKind::Node)
            row(label("Remote state"), label("Unknown"));
        return;
    }
    if (!value.is_structured()) {
        row(label("Details"), detail.section('\n', 0, 0));
        return;
    }
    int remaining = 256;
    auto append = [&](auto&& self, QTreeWidgetItem* parent, const studio::Json& object,
                      int depth) -> void {
        for (auto it = object.begin(); it != object.end() && remaining > 0; ++it) {
            --remaining;
            auto key = object.is_array() ? QString::number(it - object.begin())
                                         : QString::fromStdString(it.key());
            const auto& field = it.value();
            auto* child = new QTreeWidgetItem(
                parent,
                {key, field.is_structured() ? QString::number(field.size()) : fieldText(field)});
            if (field.is_structured() && depth < 4)
                self(self, child, field, depth + 1);
        }
    };
    append(append, properties_->invisibleRootItem(), value, 0);
}
} // namespace ui
