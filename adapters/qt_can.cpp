#include "studio/providers.hpp"
#include <QCanBus>
#include <QCanBusDevice>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QUrlQuery>
#include <QVariant>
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
std::unique_ptr<QCanBusDevice> open(const std::string& uri) {
    QUrl u(QString::fromStdString(uri), QUrl::StrictMode);
    if (!u.isValid() || u.host().isEmpty() || u.path().size() < 2 || u.hasFragment() ||
        !u.userInfo().isEmpty())
        throw std::invalid_argument("expected qtcan://plugin/device[?fd=1]");
    QString error;
    std::unique_ptr<QCanBusDevice> dev(
        QCanBus::instance()->createDevice(u.host(), u.path().mid(1), &error));
    if (!dev)
        throw std::runtime_error(error.toStdString());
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
} // namespace
void acquire_qtcan(const std::string& uri, uint32_t seconds, const EmitFrame& deliver,
                   const std::function<bool()>& stop) {
    auto dev = open(uri);
    QElapsedTimer t;
    t.start();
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
        auto native = dev->readFrame();
        f.us = t.nsecsElapsed() / 1000;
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
    dev->disconnectDevice();
    if (dev->state() == QCanBusDevice::ClosingState) {
        QEventLoop wait;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(dev.get(), &QCanBusDevice::stateChanged, &wait, [&](auto state) {
            if (state == QCanBusDevice::UnconnectedState)
                wait.quit();
        });
        QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
        deadline.start(2000);
        wait.exec();
        if (dev->state() != QCanBusDevice::UnconnectedState)
            throw std::runtime_error("frame accepted by backend; disconnect not confirmed");
    }
    return "backend_accepted";
}
} // namespace studio
