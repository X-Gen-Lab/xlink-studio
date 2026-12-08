#pragma once
#include "studio/services/topology.hpp"
#include <QtWidgets>
namespace ui {
using namespace studio;
class NetworkInspector final : public QWidget {
    std::shared_ptr<const NetworkPlan> plan_;
    QComboBox* service_;
    QLabel* summary_;
    QGraphicsScene* scene_;
    QGraphicsView* view_;
    QTreeView* paths_;
    QStandardItemModel* model_;
    Json channel_activity_ = Json::array();
    QString activity_source_;
    std::set<NodeIdentity> local_nodes_;
    void select();
    void fit();

  protected:
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;

  public:
    explicit NetworkInspector(QWidget* parent = nullptr);
    void setProject(const Deployment&);
    std::function<void(studio::NodeIdentity)> selectNode;
    void highlight(studio::NodeIdentity);
    void overlay(Json channels, QString origin, std::set<NodeIdentity> local = {});
};
} // namespace ui
