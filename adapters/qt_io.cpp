#include "studio/providers.hpp"
#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QSerialPort>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QUrlQuery>
namespace studio {
namespace {
Bytes copy(const QByteArray& data) {
    return Bytes(data.begin(), data.end());
}
template <class Device>
void receive_stream(Device& dev, QElapsedTimer& clock, uint32_t seconds, const EmitFrame& deliver,
                    const std::function<bool()>& stop) {
    dev.setReadBufferSize(256 * 1024);
    while (!stop() && (!seconds || clock.elapsed() < qint64(seconds) * 1000)) {
        if (!dev.bytesAvailable() && !dev.waitForReadyRead(50)) {
            if constexpr (std::is_same_v<Device, QTcpSocket>) {
                if (dev.state() == QAbstractSocket::UnconnectedState)
                    return;
            } else if (dev.error() != QSerialPort::TimeoutError &&
                       dev.error() != QSerialPort::NoError)
                throw std::runtime_error(dev.errorString().toStdString());
            continue;
        }
        auto chunk = dev.read(4096);
        if (chunk.isNull())
            throw std::runtime_error(dev.errorString().toStdString());
        Frame f;
        f.flags = 0;
        f.us = uint64_t(clock.nsecsElapsed() / 1000);
        f.media = StreamChunk{copy(chunk)};
        if (!deliver(f))
            return;
    }
}
} // namespace
void acquire_qt(const std::string& text, uint32_t seconds, const EmitFrame& deliver,
                const std::function<bool()>& stop) {
    QUrl url(QString::fromStdString(text), QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty() || url.hasFragment())
        throw std::invalid_argument("invalid transport URI");
    QElapsedTimer clock;
    clock.start();
    if (url.scheme() == "uart") {
        QSerialPort serial;
        auto name = url.path().isEmpty() ? url.host() : url.path();
        if (name.isEmpty())
            throw std::invalid_argument("UART requires a port name");
        auto baud = QUrlQuery(url).queryItemValue("baud");
        bool ok = true;
        int rate = baud.isEmpty() ? 115200 : baud.toInt(&ok);
        if (!ok || rate <= 0 || !serial.setBaudRate(rate))
            throw std::invalid_argument("invalid baud rate");
        serial.setPortName(name);
        if (!serial.open(QIODevice::ReadOnly))
            throw std::runtime_error(serial.errorString().toStdString());
        receive_stream(serial, clock, seconds, deliver, stop);
        return;
    }
    int port = url.port();
    QHostAddress addr;
    if (port <= 0 || port > 65535 || !addr.setAddress(url.host()))
        throw std::invalid_argument("expected an explicit IP address and port");
    if (url.scheme() == "tcp") {
        QTcpSocket tcp;
        tcp.connectToHost(addr, quint16(port), QIODevice::ReadOnly);
        if (!tcp.waitForConnected(3000))
            throw std::runtime_error(tcp.errorString().toStdString());
        receive_stream(tcp, clock, seconds, deliver, stop);
        return;
    }
    QUdpSocket udp;
    if (!udp.bind(addr, quint16(port)))
        throw std::runtime_error(udp.errorString().toStdString());
    while (!stop() && (!seconds || clock.elapsed() < qint64(seconds) * 1000)) {
        if (!udp.hasPendingDatagrams() && !udp.waitForReadyRead(50))
            continue;
        auto packet = udp.receiveDatagram();
        if (!packet.isValid())
            throw std::runtime_error(udp.errorString().toStdString());
        Frame f;
        f.flags = 0;
        f.us = uint64_t(clock.nsecsElapsed() / 1000);
        f.media = Datagram{copy(packet.data()), packet.senderAddress().toString().toStdString(),
                           quint16(packet.senderPort())};
        if (!deliver(f))
            return;
    }
}
} // namespace studio
