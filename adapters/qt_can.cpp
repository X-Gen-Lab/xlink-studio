#include "studio/providers.hpp"
#include "studio/runtime/transport_port.hpp"
#include <QCanBus>
#include <QCanBusDevice>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>
#include <QVariant>
#include <exception>
#include <mutex>
namespace studio {
Json can_devices(const std::string& selected) {
    auto* bus = QCanBus::instance();
    Json result = Json::array();
    for (auto& plugin : bus->plugins()) {
        if (!selected.empty() && plugin.toStdString() != selected)
            continue;
        QString error;
        Json devices = Json::array();
        for (auto& d : bus->availableDevices(plugin, &error))
            devices.push_back({{"name", d.name().toStdString()},
                               {"description", d.description().toStdString()},
                               {"fd", d.hasFlexibleDataRate()},
                               {"virtual", d.isVirtual()}});
        result.push_back({{"plugin", plugin.toStdString()},
                          {"devices", devices},
                          {"enumeration_error", error.toStdString()}});
    }
    if (!selected.empty() && result.empty())
        throw std::runtime_error("CAN plugin is unavailable: " + selected);
    return result;
}
namespace {
std::unique_ptr<QCanBusDevice> connect_device(const QUrl& u) {
    QString error;
    std::unique_ptr<QCanBusDevice> dev(
        QCanBus::instance()->createDevice(u.host(), u.path().mid(1), &error));
    if (!dev)
        throw std::runtime_error(error.toStdString());
    if (dev->error() != QCanBusDevice::NoError)
        throw std::invalid_argument(dev->errorString().toStdString());
    QUrlQuery q(u);
    if (q.hasQueryItem("fd")) {
        if (q.queryItemValue("fd") != "1")
            throw std::invalid_argument("expected fd=1");
        dev->setConfigurationParameter(QCanBusDevice::CanFdKey, true);
    }
    if (!dev->connectDevice())
        throw std::runtime_error(dev->errorString().toStdString());
    if (dev->state() == QCanBusDevice::ConnectingState) {
        QEventLoop wait;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(dev.get(), &QCanBusDevice::stateChanged, &wait, [&](auto state) {
            if (state != QCanBusDevice::ConnectingState)
                wait.quit();
        });
        QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
        deadline.start(3000);
        wait.exec();
    }
    if (dev->state() != QCanBusDevice::ConnectedState)
        throw std::runtime_error("CAN backend did not finish connecting");
    return dev;
}
void disconnect(QCanBusDevice& device) {
    device.disconnectDevice();
    if (device.state() != QCanBusDevice::ClosingState)
        return;
    // Some backends queue the transport close behind pending writes.
    // Keep the device and its event loop alive until that close completes.
    QEventLoop wait;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&device, &QCanBusDevice::stateChanged, &wait, [&](auto state) {
        if (state == QCanBusDevice::UnconnectedState)
            wait.quit();
    });
    QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
    deadline.start(2000);
    wait.exec();
    if (device.state() != QCanBusDevice::UnconnectedState)
        throw std::runtime_error("CAN backend disconnect was not confirmed");
}
// Qt VirtualCAN creates its process-wide TCP broker on the first thread to
// connect. That thread must service the broker even after individual sessions
// stop. Only virtualcan uses this helper; physical drivers stay on their owner.
class VirtualCanBroker {
    QThread thread_;
    QObject* dispatch_{new QObject};
    std::mutex init_mutex_;
    bool initialized_{};

  public:
    static VirtualCanBroker& instance() {
        static VirtualCanBroker broker;
        return broker;
    }
    VirtualCanBroker() {
        dispatch_->moveToThread(&thread_);
        QObject::connect(&thread_, &QThread::finished, dispatch_, &QObject::deleteLater);
        thread_.start();
        qAddPostRoutine([] { instance().stop(); });
    }
    ~VirtualCanBroker() {
        stop();
    }
    void stop() {
        thread_.quit();
        thread_.wait();
    }
    void initialize(const QUrl& uri) {
        std::lock_guard lock(init_mutex_);
        if (!initialized_) {
            prepare(uri);
            initialized_ = true;
        }
    }
    void prepare(const QUrl& uri) {
        std::exception_ptr failure;
        // Use the plugin's own listener and close the temporary client. Trying
        // on the same thread also lets the plugin re-elect a broker if an
        // external process owned the port during an earlier connection.
        QMetaObject::invokeMethod(
            dispatch_,
            [&] {
                try {
                    auto client = connect_device(uri);
                    disconnect(*client);
                } catch (...) {
                    failure = std::current_exception();
                }
            },
            Qt::BlockingQueuedConnection);
        if (failure)
            std::rethrow_exception(failure);
    }
};
std::unique_ptr<QCanBusDevice> open(const std::string& uri) {
    QUrl u(QString::fromStdString(uri), QUrl::StrictMode);
    if (!u.isValid() || u.host().isEmpty() || u.path().size() < 2 || u.hasFragment() ||
        !u.userInfo().isEmpty())
        throw std::invalid_argument("expected qtcan://plugin/device[?fd=1]");
    if (u.host() == QStringLiteral("virtualcan")) {
        auto& broker = VirtualCanBroker::instance();
        broker.initialize(u);
        try {
            return connect_device(u);
        } catch (const std::runtime_error&) {
            // A broker owned by an external process may have exited. Give the
            // same virtual listener thread one opportunity to acquire its port.
            broker.prepare(u);
        }
    }
    return connect_device(u);
}
Frame read_frame(QCanBusDevice& dev, MonoTime now, IngressIdentity ingress) {
    Frame f;
    f.us = now;
    f.ingress = ingress;
    auto native = dev.readFrame();
    f.can = native.frameId();
    f.flags = native.hasExtendedFrameFormat() ? Extended : 0;
    if (native.hasFlexibleDataRateFormat())
        f.flags |= FD;
    if (native.hasBitrateSwitch())
        f.flags |= BRS;
    if (native.hasErrorStateIndicator())
        f.flags |= ESI;
    if (native.hasLocalEcho())
        f.flags |= LocalEcho;
    if (native.frameType() == QCanBusFrame::RemoteRequestFrame)
        f.flags |= RTR;
    if (native.frameType() == QCanBusFrame::ErrorFrame) {
        f.flags |= Error;
        f.can = uint32_t(native.error());
    }
    auto bytes = native.payload();
    if (bytes.size() > 64)
        throw std::runtime_error("invalid vendor frame length");
    f.dlc = dlc_for_size(bytes.size());
    if (!(f.flags & RTR)) {
        f.size = bytes.size();
        std::copy(bytes.begin(), bytes.end(), f.data.begin());
    }
    return f;
}
class QtCanPort final : public ITransportPort {
    PortConfig config_;
    std::unique_ptr<QCanBusDevice> device_;
    bool ingesting_{true};
    std::vector<QMetaObject::Connection> connections_;

  public:
    explicit QtCanPort(PortConfig config)
        : config_(std::move(config)), device_(open(config_.source)) {}
    PortCapabilities capabilities() const override {
        return {};
    }
    SubmitResult submit(const Frame& f, TxTicket ticket, MonoTime now, MonoTime deadline) override {
        if (!device_ || !ingesting_ || config_.mode != PortMode::Participant)
            return {ticket, SubmitStatus::Denied};
        if (now >= deadline)
            return {ticket, SubmitStatus::Expired};
        if (device_->state() != QCanBusDevice::ConnectedState)
            return {ticket, SubmitStatus::Failed};
        if (device_->framesToWrite() >= 64)
            return {ticket, SubmitStatus::Busy};
        if (f.size > (f.flags & FD ? 64 : 8) || f.can > 0x1fffffff ||
            (f.flags & (RTR | Error | Gap | Tick)) || f.media.index())
            return {ticket, SubmitStatus::Failed};
        QCanBusFrame native(f.can,
                            QByteArray(reinterpret_cast<const char*>(f.data.data()), f.size));
        native.setExtendedFrameFormat(true);
        native.setFlexibleDataRateFormat(bool(f.flags & FD));
        native.setBitrateSwitch(bool(f.flags & BRS));
        return {ticket,
                device_->writeFrame(native) ? SubmitStatus::DriverAccepted : SubmitStatus::Failed};
    }
    void poll(const EmitFrame& emit, MonoTime now, size_t budget) override {
        if (!device_ || !ingesting_)
            return;
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (device_->state() != QCanBusDevice::ConnectedState ||
            device_->error() != QCanBusDevice::NoError)
            throw std::runtime_error("CAN connection interrupted: " +
                                     device_->errorString().toStdString());
        while (budget-- && device_->framesAvailable())
            if (!emit(read_frame(*device_, now, config_.ingress)))
                break;
    }
    void setWake(std::function<void()> wake) override {
        for (const auto& connection : connections_)
            QObject::disconnect(connection);
        connections_.clear();
        if (!wake)
            return;
        auto* dev = device_.get();
        connections_ = {QObject::connect(dev, &QCanBusDevice::framesReceived, dev, wake),
                        QObject::connect(dev, &QCanBusDevice::framesWritten, dev, wake),
                        QObject::connect(dev, &QCanBusDevice::stateChanged, dev, wake),
                        QObject::connect(dev, &QCanBusDevice::errorOccurred, dev, wake)};
    }
    bool writable() const override {
        return device_ && device_->framesToWrite() < 64;
    }
    void stopIngress() override {
        ingesting_ = false;
    }
    DrainStatus drain() override {
        if (!device_)
            return DrainStatus::Drained;
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (device_->error() != QCanBusDevice::NoError)
            return DrainStatus::Faulted;
        return device_->framesToWrite() ? DrainStatus::Pending : DrainStatus::Drained;
    }
    void close() override {
        ingesting_ = false;
        if (device_) {
            disconnect(*device_);
            device_.reset();
        }
    }
};
} // namespace

std::unique_ptr<ITransportPort> open_qtcan_port(const PortConfig& config) {
    return std::make_unique<QtCanPort>(config);
}
void acquire_qtcan(const std::string& uri, uint32_t seconds, const EmitFrame& deliver,
                   const std::function<bool()>& stop, const std::function<void()>& ready) {
    auto dev = open(uri);
    QElapsedTimer t;
    t.start();
    if (ready)
        ready();
    while (!stop() && (!seconds || t.elapsed() < qint64(seconds) * 1000)) {
        Frame f;
        if (!dev->framesAvailable()) {
            QEventLoop wait;
            QTimer deadline;
            deadline.setSingleShot(true);
            QObject::connect(dev.get(), &QCanBusDevice::framesReceived, &wait, &QEventLoop::quit);
            QObject::connect(dev.get(), &QCanBusDevice::stateChanged, &wait, &QEventLoop::quit);
            QObject::connect(dev.get(), &QCanBusDevice::errorOccurred, &wait, &QEventLoop::quit);
            QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
            deadline.start(50);
            wait.exec();
            if (dev->state() != QCanBusDevice::ConnectedState ||
                dev->error() != QCanBusDevice::NoError)
                throw std::runtime_error("CAN connection interrupted: " +
                                         dev->errorString().toStdString());
            if (!dev->framesAvailable()) {
                f.flags = Tick;
                f.us = t.nsecsElapsed() / 1000;
                if (!deliver(f))
                    break;
                continue;
            }
        }
        f = read_frame(*dev, t.nsecsElapsed() / 1000, {});
        if (!deliver(f))
            break;
    }
    dev->disconnectDevice();
}
std::string submit_qtcan(const std::string& uri, const Frame& f) {
    auto dev = open(uri);
    QCanBusFrame native(f.can, QByteArray(reinterpret_cast<const char*>(f.data.data()), f.size));
    native.setExtendedFrameFormat(true);
    native.setFlexibleDataRateFormat(bool(f.flags & FD));
    if (!dev->writeFrame(native))
        throw std::runtime_error(dev->errorString().toStdString());
    if (dev->framesToWrite() && !dev->waitForFramesWritten(1000))
        throw std::runtime_error("frame accepted by backend; completion unknown");
    disconnect(*dev);
    return "backend_accepted";
}
} // namespace studio
