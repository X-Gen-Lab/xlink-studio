#include "studio/runtime/session.hpp"
#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QSocketNotifier>
#include <QTimer>
#include <atomic>
#include <climits>
#include <utility>

namespace studio {
namespace {
class QtWait final : public QObject, public IOwnerWait {
    QEventLoop loop_;
    std::atomic_bool posted_{};
    bool delivered_{};
    const QEvent::Type type_{static_cast<QEvent::Type>(QEvent::registerEventType())};
    bool event(QEvent* e) override {
        if (e->type() != type_)
            return QObject::event(e);
        posted_.store(false);
        delivered_ = true;
        loop_.quit();
        return true;
    }

  public:
    void notify() override {
        if (!posted_.exchange(true))
            QCoreApplication::postEvent(this, new QEvent(type_));
    }
    void wait(std::optional<MonoTime> delay, std::span<const PortInterest> interests) override {
        if (std::exchange(delivered_, false) || (delay && !*delay))
            return;
        QTimer timer;
        timer.setSingleShot(true);
        timer.setTimerType(Qt::PreciseTimer);
        if (delay) {
            connect(&timer, &QTimer::timeout, &loop_, &QEventLoop::quit);
            timer.start(int(std::min<MonoTime>((*delay + 999) / 1000, INT_MAX)));
        }
        std::vector<std::unique_ptr<QSocketNotifier>> notifiers;
        auto watch = [&](int fd, QSocketNotifier::Type type) {
            auto n = std::make_unique<QSocketNotifier>(fd, type);
            connect(n.get(), &QSocketNotifier::activated, &loop_, &QEventLoop::quit);
            notifiers.push_back(std::move(n));
        };
        for (auto i : interests) {
            watch(i.fd, QSocketNotifier::Read);
            if (i.writable)
                watch(i.fd, QSocketNotifier::Write);
        }
        loop_.exec();
    }
};
} // namespace
std::unique_ptr<IOwnerWait> make_qt_wait() {
    return std::make_unique<QtWait>();
}
} // namespace studio
