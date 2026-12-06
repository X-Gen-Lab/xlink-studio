#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildNetwork() {
    auto net = page("network", tr("网络与 Flow"));
    network_ = tree({"链路", "Flow", "绑定", "源节点 → 目的节点", "Schema"});
    auto topology = new QSplitter(Qt::Vertical);
    topology_ = tree({"部署对象", "身份依据"});
    topology_->setRootIsDecorated(true);
    topology_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    topology->addWidget(topology_);
    topology->addWidget(network_);
    network_inspector_ = new NetworkInspector;
    topology->insertWidget(0, network_inspector_);
    net->addWidget(topology);
}

} // namespace ui
