#pragma once
#ifndef Q_MOC_RUN
#include "studio/host.hpp"
#endif
#include <QObject>
namespace ui {
struct EntityRef {
    QString deployment, session, kind, key;
    std::optional<studio::NodeIdentity> node;
    std::optional<studio::RecordRef> record;
};
class WorkspaceContext final : public QObject {
    Q_OBJECT
    QString deployment_, session_;
    uint64_t revision_{};
    std::optional<EntityRef> selection_;
    std::optional<uint64_t> time_;

  public:
    void bind(QString deployment, QString session = {}) {
        if (deployment == deployment_ && session == session_)
            return;
        deployment_ = std::move(deployment);
        session_ = std::move(session);
        ++revision_;
        selection_.reset();
        time_.reset();
        Q_EMIT scopeChanged();
        Q_EMIT selectionChanged();
        Q_EMIT timeChanged();
    }
    void select(QString kind, QString key, std::optional<studio::NodeIdentity> node = {},
                std::optional<studio::RecordRef> raw = {}) {
        selection_ = EntityRef{deployment_, session_, std::move(kind), std::move(key), node, raw};
        Q_EMIT selectionChanged();
    }
    void seek(uint64_t t) {
        if (time_ == t)
            return;
        time_ = t;
        Q_EMIT timeChanged();
    }
    const auto& selection() const {
        return selection_;
    }
    const auto& time() const {
        return time_;
    }
    uint64_t revision() const {
        return revision_;
    }
    const auto& deployment() const {
        return deployment_;
    }
    const auto& session() const {
        return session_;
    }
  Q_SIGNALS:
    void selectionChanged();
    void timeChanged();
    void scopeChanged();
};
} // namespace ui
