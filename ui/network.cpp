#include "network.hpp"
#include <queue>
namespace ui {
using namespace studio;
namespace {
QString name(StationId id) {
    return QString("%1 / %2").arg(id.first).arg(id.second);
}
QList<QStandardItem*> cells(const QStringList& text) {
    QList<QStandardItem*> row;
    for (auto& v : text)
        row.append(new QStandardItem(v));
    return row;
}
} // namespace
NetworkInspector::NetworkInspector(QWidget* parent) : QWidget(parent) {
    auto layout = new QVBoxLayout(this);
    auto bar = new QHBoxLayout;
    bar->addWidget(new QLabel(tr("Declared path")));
    service_ = new QComboBox;
    service_->setObjectName("networkService");
    bar->addWidget(service_);
    summary_ = new QLabel;
    summary_->setWordWrap(true);
    bar->addWidget(summary_, 1);
    layout->addLayout(bar);
    auto split = new QSplitter(Qt::Vertical);
    layout->setContentsMargins(8, 8, 8, 8);
    scene_ = new QGraphicsScene(this);
    view_ = new QGraphicsView(scene_);
    connect(scene_, &QGraphicsScene::selectionChanged, this, [this] {
        auto selected = scene_->selectedItems();
        if (selected.size() != 1 || !selectNode)
            return;
        auto* item = selected.front();
        selectNode({uint16_t(item->data(0).toUInt()), uint16_t(item->data(1).toUInt()),
                    item->data(2).toULongLong()});
    });
    view_->setRenderHint(QPainter::Antialiasing);
    view_->setDragMode(QGraphicsView::ScrollHandDrag);
    split->addWidget(view_);
    paths_ = new QTreeView;
    paths_->setObjectName("networkPaths");
    model_ = new QStandardItemModel(this);
    paths_->setModel(model_);
    paths_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    split->addWidget(paths_);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 1);
    split->setSizes({360, 180});
    layout->addWidget(split, 1);
    connect(service_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { select(); });
}
void NetworkInspector::setProject(const Deployment& d) {
    channel_activity_.clear();
    activity_source_.clear();
    local_nodes_.clear();
    plan_ = d.network;
    {
        QSignalBlocker quiet(service_);
        service_->clear();
        if (plan_)
            for (auto& [id, r] : plan_->calls)
                service_->addItem(QString::fromStdString(r.name), id);
    }
    setVisible(bool(plan_));
    select();
}
void NetworkInspector::overlay(Json channels, QString origin, std::set<NodeIdentity> local) {
    channel_activity_ = std::move(channels);
    activity_source_ = std::move(origin);
    local_nodes_ = std::move(local);
    select();
}
void NetworkInspector::select() {
    model_->clear();
    scene_->clear();
    summary_->clear();
    if (!plan_)
        return;
    model_->setHorizontalHeaderLabels(
        {tr("Declared topology"), tr("Interface / medium"), tr("Deadline and capacity")});
    std::set<uint16_t> selected;
    if (service_->currentIndex() >= 0) {
        auto id = service_->currentData().toUInt();
        auto report = plan_->path(id);
        summary_->setText(tr("Round trip %1 µs · deadline %2 µs · handler %3 µs")
                              .arg(report.at("total_us").get<uint64_t>())
                              .arg(report.at("deadline_us").get<uint32_t>())
                              .arg(report.at("handler_us").get<uint32_t>()));
        for (auto direction : {"forward", "feedback"}) {
            auto& path = report.at(direction);
            auto row =
                cells({QString(direction) == "forward" ? tr("Forward path") : tr("Feedback path"),
                       {},
                       QString("%1 µs").arg(path.at("bound_us").get<uint64_t>())});
            model_->appendRow(row);
            for (auto& hop : path.at("hops")) {
                auto ch = hop.at("channel").get<uint16_t>();
                selected.insert(ch);
                auto& c = plan_->channels.at(ch);
                auto from = hop.at("from").get<StationId>(), to = hop.at("to").get<StationId>();
                auto entry =
                    cells({name(from) + " → " + name(to),
                           QString("%1 · %2").arg(c.interface).arg(c.fd ? "CAN FD" : "Classic"),
                           QString("%1 µs · %2 B")
                               .arg(hop.at("bound_us").get<uint32_t>())
                               .arg(c.max_record)});
                entry[0]->setToolTip(QString::fromStdString(hop.dump(2)));
                row.front()->appendRow(entry);
            }
        }
    }
    for (auto& rule : plan_->proxies) {
        auto& a = plan_->calls.at(rule.upstream);
        auto& b = plan_->calls.at(rule.downstream);
        model_->appendRow(
            cells({tr("Cross-domain proxy"), QString::fromStdString(a.name + " → " + b.name),
                   tr("回程预留 %1 µs").arg(rule.reply_reserve_us)}));
    }
    for (auto& [id, g] : plan_->groups) {
        auto row = cells({tr("组播 %1").arg(g.address), tr("%1 条通道").arg(g.tree.size()),
                          tr("Generation %1").arg(g.generation)});
        model_->appendRow(row);
        for (auto s : g.subscribers)
            row.front()->appendRow(cells({name(s), tr("本地订阅"), QString::number(g.endpoint)}));
    }
    paths_->expandAll();
    for (int i = 0; i < 3; ++i)
        paths_->resizeColumnToContents(i);
    std::map<StationId, QPointF> positions;
    // Each connected component gets its own row. Breadth-first depth aligns hops.
    int base = 0;
    for (auto& [root, station] : plan_->stations) {
        if (positions.contains(root))
            continue;
        std::queue<std::pair<StationId, int>> pending;
        std::map<int, int> rows;
        pending.push({root, 0});
        positions[root] = {};
        int height = 1;
        while (!pending.empty()) {
            auto [id, depth] = pending.front();
            pending.pop();
            auto row = rows[depth]++;
            positions[id] = QPointF(depth * 194, (base + row) * 104);
            height = std::max(height, row + 1);
            for (auto& [_, c] : plan_->channels) {
                if (c.a != id && c.b != id)
                    continue;
                auto next = c.other(id);
                if (!positions.contains(next)) {
                    positions[next] = {};
                    pending.push({next, depth + 1});
                }
            }
        }
        base += height;
    }
    auto fg = palette().color(QPalette::Text), bg = palette().color(QPalette::Base);
    for (auto& [id, c] : plan_->channels) {
        auto a = positions.at(c.a), b = positions.at(c.b);
        auto pen = QPen(selected.contains(id) ? QColor("#158698") : palette().color(QPalette::Mid),
                        selected.contains(id) ? 3 : 1);
        auto* line = scene_->addLine(QLineF(a, b), pen);
        line->setToolTip(
            tr("通道 %1 · 接口 %2 · 映射代次 %3").arg(id).arg(c.interface).arg(c.generation));
        QString annotation = c.fd ? "FD" : "Classic";
        uint64_t frames{};
        for (const auto& row : channel_activity_)
            if (row.at("channel") == id && row.at("interface") == c.interface &&
                row.at("link_generation") == c.link_generation) {
                frames += row.at("frames").get<uint64_t>();
                line->setToolTip(line->toolTip() + "\n" + QString::fromStdString(row.dump()));
            }
        if (!activity_source_.isEmpty()) {
            annotation += frames ? QString(" · %1 %2").arg(activity_source_).arg(frames)
                                 : tr(" · unobserved");
            if (frames)
                line->setPen(QPen(QColor("#60A5FA"), 4));
        }
        auto label = scene_->addSimpleText(annotation);
        label->setBrush(fg);
        label->setPos((a + b) / 2 - QPointF(15, 21));
    }
    for (auto& [id, pos] : positions) {
        auto& s = plan_->stations.at(id);
        auto box = scene_->addRect(-61, -27, 122, 54, QPen(QColor("#548B9D"), 1.5),
                                   palette().brush(QPalette::Window));
        box->setPos(pos);
        box->setData(0, id.first);
        box->setData(1, id.second);
        box->setData(2, QVariant::fromValue(qulonglong(s.generation)));
        box->setFlag(QGraphicsItem::ItemIsSelectable);
        auto label = scene_->addSimpleText(QString::fromStdString(s.device) + "\n" + name(id));
        QFont font = view_->font();
        font.setPointSizeF(11);
        label->setFont(font);
        label->setBrush(fg);
        label->setAcceptedMouseButtons(Qt::NoButton);
        label->setPos(
            pos - QPointF(label->boundingRect().width() / 2, label->boundingRect().height() / 2));
        box->setToolTip(tr("Declared generation %1").arg(s.generation));
        if (local_nodes_.contains(NodeIdentity{id.first, id.second, s.generation})) {
            box->setPen(QPen(QColor("#14B8A6"), 4));
            label->setText(label->text() + tr(" · Local runtime"));
        }
    }
    scene_->setSceneRect(scene_->itemsBoundingRect().adjusted(-12, -12, 12, 12));
    fit();
}
void NetworkInspector::highlight(NodeIdentity node) {
    QSignalBlocker block(scene_);
    scene_->clearSelection();
    for (auto* item : scene_->items())
        if (item->flags().testFlag(QGraphicsItem::ItemIsSelectable) &&
            item->data(0).toUInt() == node.domain && item->data(1).toUInt() == node.node &&
            item->data(2).toULongLong() == node.generation) {
            item->setSelected(true);
            view_->ensureVisible(item);
            return;
        }
}
void NetworkInspector::fit() {
    if (!scene_->items().empty())
        view_->fitInView(scene_->sceneRect(), Qt::KeepAspectRatio);
}
void NetworkInspector::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    fit();
}
void NetworkInspector::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    fit();
}
} // namespace ui
