#include "../ui/network.hpp"
#include <iostream>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        if (argc != 2)
            return 1;
        auto d = studio::Deployment::load(argv[1]);
        ui::NetworkInspector w;
        w.resize(1000, 500);
        w.setProject(d);
        w.show();
        app.processEvents();
        auto* service = w.findChild<QComboBox*>("networkService");
        auto* view = w.findChild<QTreeView*>("networkPaths");
        auto* graph = w.findChild<QGraphicsView*>();
        if (!service || !view || !graph || graph->scene()->items().empty() || service->count() != 3)
            return 2;
        auto model = view->model();
        if (model->rowCount(model->index(0, 0)) != 3 || model->rowCount(model->index(1, 0)) != 3)
            return 3;
        service->setCurrentIndex(service->findData(3));
        if (model->rowCount(model->index(0, 0)) != 1)
            return 4;
        auto tip = model->index(0, 0, model->index(1, 0)).data(Qt::ToolTipRole).toString();
        if (!tip.contains("mapping_generation") || !tip.contains("bound_us"))
            return 5;
        auto& ch = d.network->channels.begin()->second;
        w.overlay(studio::Json::array({{{"channel", ch.id},
                                        {"interface", ch.interface},
                                        {"link_generation", ch.link_generation},
                                        {"frames", 7},
                                        {"last_record", 42}}}),
                  "simulation");
        bool anchored = false;
        for (auto* item : graph->scene()->items())
            anchored |= item->toolTip().contains("last_record");
        if (!anchored)
            return 8;
        w.overlay(studio::Json::array(), {});
        for (auto* item : graph->scene()->items())
            if (item->toolTip().contains("last_record"))
                return 9;
        w.setProject(studio::Deployment::example());
        if (w.isVisible() || model->rowCount() != 0)
            return 6;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 7;
    }
}
