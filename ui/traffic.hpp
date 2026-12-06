#pragma once
#include "studio/analysis/signals.hpp"
#include "studio/host.hpp"
#include <QAbstractTableModel>
#include <QMouseEvent>
#include <QPainter>
#include <QTextStream>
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
    int limit = 20000;
    uint64_t evictions{};
    void capacity(int value) {
        limit = std::clamp(value, 10000, 50000);
        int excess = rowCount() - limit;
        if (excess > 0) {
            beginRemoveRows({}, 0, excess - 1);
            rows_.erase(rows_.begin(), rows_.begin() + excess);
            evictions += excess;
            endRemoveRows();
        }
    }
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
        evictions = 0;
        endResetModel();
    }
    void append(std::deque<Observation>& items) {
        if (items.empty())
            return;
        while (int(items.size()) > limit) {
            items.pop_front();
            ++evictions;
        }
        int remove = std::max(0, rowCount() + int(items.size()) - limit);
        if (remove) {
            evictions += remove;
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
    using Point = studio::SignalSample;
    std::deque<Point> points_, frozen_;
    const studio::SignalStore* store_{};
    std::optional<studio::SignalKey> overlay_;
    std::vector<Point> frozen_overlay_;
    bool frozen{}, discontinuity{}, triggered_{};
    uint64_t end_us_{}, frozen_end_{}, cursor_{};
    std::optional<double> trigger_;
    const auto& visiblePoints() const {
        return frozen ? frozen_ : points_;
    }
    std::pair<uint64_t, uint64_t> range() const {
        auto end = frozen ? frozen_end_ : end_us_;
        return {end > 10000000 ? end - 10000000 : 0, std::max<uint64_t>(end, 1)};
    }

    std::string name_, unit_;
    InterfaceId interface_{};
    uint32_t flow_{};

  public:
    std::function<void(uint64_t)> onCursor;
    std::function<void()> onTrigger;
    void compare(std::optional<studio::SignalKey> signal) {
        overlay_ = std::move(signal);
        frozen_overlay_.clear();
        if (frozen && store_ && overlay_)
            frozen_overlay_ = store_->recent(*overlay_, 10000000, 20000);
        update();
    }
    void setTrigger(std::optional<double> value) {
        trigger_ = value;
        triggered_ = false;
    }
    void setCursor(uint64_t t) {
        cursor_ = t;
        update();
    }
    void gap() {
        discontinuity = true;
    }
    void freeze(bool hold) {
        if (frozen == hold)
            return;
        frozen = hold;
        if (hold) {
            frozen_ = points_;
            if (store_ && overlay_)
                frozen_overlay_ = store_->recent(*overlay_, 10000000, 20000);
            frozen_end_ = end_us_;
        } else
            frozen_.clear();
        update();
    }
    void exportCsv(QTextStream& out) const {
        out << "time_us,value,gap_before\n";
        for (auto& p : visiblePoints())
            out << p.us << ',' << QString::number(p.y, 'g', 16) << ',' << int(p.gap) << '\n';
    }
    void select(InterfaceId interface, uint32_t flow, std::string name,
                const studio::SignalStore* store = nullptr) {
        store_ = store;
        interface_ = interface;
        flow_ = flow;
        name_ = std::move(name);
        clear();
        if (store) {
            studio::SignalKey key{interface_, flow_, name_};
            auto history = store->recent(key, 10000000, 20000);
            points_.assign(history.begin(), history.end());
            unit_ = store->unit(key);
            if (!points_.empty())
                end_us_ = points_.back().us;
            if (frozen) {
                frozen_ = points_;
                frozen_end_ = end_us_;
            }
        }
    }
    void append(const Observation& o) {
        end_us_ = std::max(end_us_, o.raw.us);
        if ((o.raw.flags & Gap) || o.state == "gap") {
            if (!o.raw.ingress.interface || o.raw.ingress.interface == interface_)
                discontinuity = true;
            return;
        }
        auto interface = o.raw.ingress.interface ? o.raw.ingress.interface : 1;
        if (interface != interface_ || !o.detail.contains("fields") || o.detail.at("flow") != flow_)
            return;
        for (auto& f : o.detail["fields"])
            if (f.at("name") == name_) {
                unit_ = f.at("unit");
                double value = f.at("value");
                bool cross = trigger_ && !triggered_ && !discontinuity && !points_.empty() &&
                             points_.back().y < *trigger_ && value >= *trigger_;
                points_.push_back({o.raw.us, value, discontinuity});
                discontinuity = false;
                if (cross) {
                    triggered_ = true;
                    if (onTrigger)
                        onTrigger();
                }
                while (points_.size() > 20000 || points_.back().us - points_.front().us > 10000000)
                    points_.pop_front();
            }
    }
    void clear() {
        points_.clear();
        frozen_.clear();
        overlay_.reset();
        frozen_overlay_.clear();
        end_us_ = frozen_end_ = cursor_ = 0;
        discontinuity = false;
        triggered_ = false;
        update();
    }

  protected:
    void mousePressEvent(QMouseEvent* e) override {
        QRect plot = rect().adjusted(74, 35, overlay_ ? -72 : -24, -42);
        if (!plot.contains(e->position().toPoint()) || !onCursor)
            return;
        auto [lo, hi] = range();
        onCursor(lo +
                 uint64_t((hi - lo) *
                          std::clamp((e->position().x() - plot.left()) / plot.width(), 0., 1.)));
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#142431"));
        QRect plot = rect().adjusted(74, 35, overlay_ ? -72 : -24, -42);
        if (plot.width() < 10 || plot.height() < 10)
            return;
        p.setPen(QColor("#345061"));
        for (int i = 0; i <= 5; i++) {
            int y = plot.top() + plot.height() * i / 5;
            p.drawLine(plot.left(), y, plot.right(), y);
        }
        p.setPen(QColor("#cadde6"));
        p.drawText(12, 21, qs(std::to_string(flow_) + "  /  " + name_ + "  " + unit_));
        const auto& points = visiblePoints();
        if (points.empty()) {
            p.drawText(plot, Qt::AlignCenter, "等待采样");
            return;
        }
        auto [low, high] = std::minmax_element(points.begin(), points.end(),
                                               [](auto a, auto b) { return a.y < b.y; });
        double ymin = low->y, ymax = high->y;
        if (ymin == ymax) {
            ymin -= 1;
            ymax += 1;
        }
        p.drawText(8, plot.top() + 6, QString::number(ymax, 'g', 5));
        p.drawText(8, plot.bottom(), QString::number(ymin, 'g', 5));
        auto [start, until] = range();
        uint64_t duration = std::max<uint64_t>(1, until - start);
        p.drawText(plot.topRight() - QPoint(160, 7),
                   QString("min %1   max %2").arg(low->y, 0, 'g', 5).arg(high->y, 0, 'g', 5));
        if (cursor_ >= start && cursor_ <= until) {
            int x = plot.left() + int(double(cursor_ - start) / duration * plot.width());
            p.setPen(QPen(QColor("#F59E0B"), 1, Qt::DashLine));
            p.drawLine(x, plot.top(), x, plot.bottom());
            p.setPen(QColor("#cadde6"));
        }
        p.drawText(plot.left(), height() - 12, QString::number(start / 1e6, 'f', 3) + " s");
        p.drawText(plot.right() - 75, height() - 12, QString::number(until / 1e6, 'f', 3) + " s");
        auto trace = [&](const auto& points, double ymin, double ymax, QColor color) {
            auto y = [&](double v) {
                return plot.bottom() - int((v - ymin) / (ymax - ymin) * plot.height());
            };
            int last = -1, lo = 0, hi = 0, first = 0, end = 0;
            QPoint previous;
            bool have = false;
            p.setPen(QPen(color, 1.4));
            auto flush = [&] {
                if (last < 0)
                    return;
                if (have)
                    p.drawLine(previous, {last, first});
                p.drawLine(last, lo, last, hi);
                previous = {last, end};
                have = true;
            };
            for (auto pt : points) {
                if (pt.us < start || pt.us > until)
                    continue;
                if (pt.gap) {
                    flush();
                    have = false;
                    last = -1;
                }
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
        };
        trace(points, ymin, ymax, QColor("#69dec7"));
        if (overlay_ && store_) {
            std::vector<Point> live;
            if (!frozen)
                live = store_->recent(*overlay_, 10000000, 20000);
            const auto& series = frozen ? frozen_overlay_ : live;
            auto first = std::lower_bound(series.begin(), series.end(), start,
                                          [](const Point& pt, uint64_t us) { return pt.us < us; });
            auto last = std::upper_bound(first, series.end(), until,
                                         [](uint64_t us, const Point& pt) { return us < pt.us; });
            if (first == last)
                return;
            auto [lo, hi] = std::minmax_element(
                first, last, [](const Point& a, const Point& b) { return a.y < b.y; });
            double lower = lo->y, upper = hi->y;
            if (lower == upper) {
                lower -= 1;
                upper += 1;
            }
            QColor color("#60A5FA");
            p.setPen(color);
            p.drawText(plot.right() + 4, plot.top() + 6, QString::number(upper, 'g', 5));
            p.drawText(plot.right() + 4, plot.bottom(), QString::number(lower, 'g', 5));
            p.drawText(plot.left(), height() - 27,
                       qs(overlay_->field + " · " + store_->unit(*overlay_)));
            trace(series, lower, upper, color);
        }
    }
};
} // namespace ui
