#pragma once
#include "../../traffic.hpp"
#include "studio/analysis/query.hpp"
#include <QSortFilterProxyModel>
namespace ui {
class TrafficFilter final : public QSortFilterProxyModel {
    const Traffic& traffic_;
    const studio::Deployment* deployment_{};
    studio::TrafficQuery query_;

  public:
    explicit TrafficFilter(const Traffic& traffic, QObject* parent)
        : QSortFilterProxyModel(parent), traffic_(traffic) {}
    void project(const studio::Deployment* d) {
        deployment_ = d;
        invalidateFilter();
    }
    void expression(std::string text) {
        query_ = studio::TrafficQuery(text);
        invalidateFilter();
    }

  protected:
    bool filterAcceptsRow(int row, const QModelIndex&) const override {
        return deployment_ && query_.matches(traffic_.at(row), *deployment_);
    }
};
} // namespace ui
