#pragma once
#include "studio/host.hpp"
#include <QAbstractTableModel>
#include <QPainter>
#include <QWidget>
#include <cmath>
#include <deque>
namespace ui {
using namespace studio;
inline QString qs(const std::string& s) {
    return QString::fromStdString(s);
}
class Traffic : public QAbstractTableModel {
    std::deque<Observation> rows_;

  public:
    static constexpr int limit = 2048;
    int rowCount(const QModelIndex& = {}) const override {
        return int(rows_.size());
    }
    int columnCount(const QModelIndex& = {}) const override {
        return 7;
    }
    QVariant headerData(int c, Qt::Orientation side, int role) const override {
        if (side != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        const char* names[] = {"记录",     "接收时间 · s", "CAN ID", "DLC",
                               "解析状态", "数据 · HEX",   "接口"};
        return QString::fromUtf8(names[c]);
    }
    QVariant data(const QModelIndex& i, int role) const override {
        if (!i.isValid() || role != Qt::DisplayRole)
            return {};
        const auto& o = rows_.at(i.row());
        switch (i.column()) {
        case 0:
            return QString::number(o.raw.id);
        case 1:
            return QString::number(double(o.raw.us) / 1e6, 'f', 6);
        case 2:
            if (o.raw.media.index())
                return {};
            return QString("%1").arg(o.raw.can, 8, 16, QChar('0')).toUpper();
        case 3:
            if (o.raw.media.index())
                return {};
            return o.raw.dlc;
        case 4:
            return qs(o.state);
        case 6:
            return o.raw.ingress.interface ? QVariant(o.raw.ingress.interface) : QVariant{};
        default: {
            auto bytes = o.raw.bytes();
            return qs(hex(bytes.data(), std::min<size_t>(bytes.size(), 64))).toUpper();
        }
        }
    }
    void clear() {
        beginResetModel();
        rows_.clear();
        endResetModel();
    }
    void append(std::deque<Observation>& items) {
        if (items.empty())
            return;
        while (int(items.size()) > limit)
            items.pop_front();
        int remove = std::max(0, rowCount() + int(items.size()) - limit);
        if (remove) {
            beginRemoveRows({}, 0, remove - 1);
            rows_.erase(rows_.begin(), rows_.begin() + remove);
            endRemoveRows();
        }
        beginInsertRows({}, rowCount(), rowCount() + int(items.size()) - 1);
        for (auto& item : items)
            rows_.push_back(std::move(item));
        endInsertRows();
    }
    const Observation& at(int n) const {
        return rows_.at(n);
    }
    const Frame* frame(uint64_t id) const {
        for (auto& o : rows_)
            if (o.raw.id == id)
                return &o.raw;
        return nullptr;
    }
};
class Scope : public QWidget {
    struct Point {
        uint64_t us;
        double y;
    };
    std::deque<Point> points_;
    std::string name_, unit_;
    InterfaceId interface_{};
    uint32_t flow_{};

  public:
    void select(InterfaceId interface, uint32_t flow, std::string name) {
        interface_ = interface;
        flow_ = flow;
        name_ = std::move(name);
        points_.clear();
        update();
    }
    void append(const Observation& o) {
        auto interface = o.raw.ingress.interface ? o.raw.ingress.interface : 1;
        if (interface != interface_ || !o.detail.contains("fields") || o.detail.at("flow") != flow_)
            return;
        for (auto& f : o.detail["fields"])
            if (f.at("name") == name_) {
                unit_ = f.at("unit");
                points_.push_back({o.raw.us, f.at("value")});
                while (points_.size() > 20000 || points_.back().us - points_.front().us > 10000000)
                    points_.pop_front();
            }
    }
    void clear() {
        points_.clear();
        update();
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#142431"));
        QRect plot = rect().adjusted(74, 35, -24, -42);
        if (plot.width() < 10 || plot.height() < 10)
            return;
        p.setPen(QColor("#345061"));
        for (int i = 0; i <= 5; i++) {
            int y = plot.top() + plot.height() * i / 5;
            p.drawLine(plot.left(), y, plot.right(), y);
        }
        p.setPen(QColor("#cadde6"));
        p.drawText(12, 21, qs(std::to_string(flow_) + "  /  " + name_ + "  " + unit_));
        if (points_.empty()) {
            p.drawText(plot, Qt::AlignCenter, "等待采样");
            return;
        }
        auto [low, high] = std::minmax_element(points_.begin(), points_.end(),
                                               [](auto a, auto b) { return a.y < b.y; });
        double ymin = low->y, ymax = high->y;
        if (ymin == ymax) {
            ymin -= 1;
            ymax += 1;
        }
        p.drawText(8, plot.top() + 6, QString::number(ymax, 'g', 5));
        p.drawText(8, plot.bottom(), QString::number(ymin, 'g', 5));
        uint64_t start = points_.front().us,
                 duration = std::max<uint64_t>(1, points_.back().us - start);
        p.drawText(plot.left(), height() - 12, QString::number(start / 1e6, 'f', 3) + " s");
        p.drawText(plot.right() - 75, height() - 12,
                   QString::number(points_.back().us / 1e6, 'f', 3) + " s");
        auto y = [&](double v) {
            return plot.bottom() - int((v - ymin) / (ymax - ymin) * plot.height());
        };
        int last = -1, lo = 0, hi = 0, first = 0, end = 0;
        QPoint previous;
        bool have = false;
        p.setPen(QPen(QColor("#69dec7"), 1.4));
        auto flush = [&] {
            if (last < 0)
                return;
            if (have)
                p.drawLine(previous, {last, first});
            p.drawLine(last, lo, last, hi);
            previous = {last, end};
            have = true;
        };
        for (auto pt : points_) {
            int x = plot.left() + int(double(pt.us - start) / duration * plot.width());
            int v = y(pt.y);
            if (x != last) {
                flush();
                last = x;
                lo = hi = first = v;
            }
            lo = std::min(lo, v);
            hi = std::max(hi, v);
            end = v;
        }
        flush();
    }
};
} // namespace ui
