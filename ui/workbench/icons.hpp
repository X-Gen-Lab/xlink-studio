#pragma once
#include <QtWidgets>
namespace ui {
enum class ToolIcon { Project, Network, Monitor, Operate, Lab, Sessions, Settings };
class WorkspaceIcon final : public QIconEngine {
    ToolIcon kind_;

  public:
    explicit WorkspaceIcon(ToolIcon kind) : kind_(kind) {}
    QIconEngine* clone() const override {
        return new WorkspaceIcon(kind_);
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap result(size);
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, result.rect(), mode, state);
        return result;
    }
    void paint(QPainter* p, const QRect& bounds, QIcon::Mode mode, QIcon::State state) override {
        p->save();
        auto side = std::min(bounds.width(), bounds.height());
        p->translate(bounds.center().x() - side / 2., bounds.center().y() - side / 2.);
        p->scale(side / 24., side / 24.);
        p->setRenderHint(QPainter::Antialiasing);
        auto color = state == QIcon::On
                         ? QColor("#36CBB9")
                         : qApp->palette().color(mode == QIcon::Disabled ? QPalette::Disabled
                                                                         : QPalette::Active,
                                                 QPalette::WindowText);
        p->setPen(QPen(color, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        auto line = [&](std::initializer_list<QPointF> pts) { p->drawPolyline(QPolygonF(pts)); };
        switch (kind_) {
        case ToolIcon::Project:
            line({{2, 7}, {2, 5}, {8, 5}, {10, 7}, {21, 7}, {21, 19}, {2, 19}, {2, 7}, {21, 7}});
            break;
        case ToolIcon::Network:
            p->drawEllipse(QPointF(12, 5), 2.5, 2.5);
            line({{12, 8}, {12, 12}, {5, 12}, {5, 15}});
            line({{12, 12}, {19, 12}, {19, 15}});
            p->drawRoundedRect(QRectF(2, 15, 6, 5), 1, 1);
            p->drawRoundedRect(QRectF(16, 15, 6, 5), 1, 1);
            break;
        case ToolIcon::Monitor:
            p->drawRoundedRect(QRectF(2, 4, 20, 16), 2, 2);
            line({{4, 13}, {7, 13}, {9, 8}, {12, 17}, {15, 10}, {17, 13}, {20, 13}});
            break;
        case ToolIcon::Operate:
            line({{3, 7}, {19, 7}, {15, 3}});
            line({{20, 17}, {4, 17}, {8, 21}});
            break;
        case ToolIcon::Lab:
            line({{8, 3}, {16, 3}});
            line({{10, 3}, {10, 10}, {4, 19}, {5, 21}, {19, 21}, {20, 19}, {14, 10}, {14, 3}});
            line({{8, 15}, {16, 15}});
            break;
        case ToolIcon::Sessions:
            p->drawRoundedRect(QRectF(4, 3, 16, 18), 2, 2);
            line({{8, 8}, {16, 8}});
            line({{8, 12}, {16, 12}});
            line({{8, 16}, {13, 16}});
            break;
        case ToolIcon::Settings:
            for (int y : {6, 12, 18}) {
                int x = y == 12 ? 15 : 9;
                p->drawLine(3, y, x - 2, y);
                p->drawLine(x + 2, y, 21, y);
                p->drawEllipse(QPointF(x, y), 2, 2);
            }
            break;
        }
        p->restore();
    }
};
} // namespace ui
