#pragma once
#include "studio/providers.hpp"
#include <QDialog>
namespace ui {
struct ConnectionChoice {
    QString mode, provider, source;
    studio::InterfaceId interface{};
    studio::NodeIdentity node{};
    uint32_t can{};
    bool fd{};
    uint32_t sample{};
};
std::optional<ConnectionChoice> chooseConnection(QWidget*, const studio::Deployment&);
} // namespace ui
