#include "connection.hpp"
#include "studio/application/connection_capability.hpp"
#include <QtWidgets>
#include <set>
namespace ui {
using namespace studio;
std::optional<ConnectionChoice> chooseConnection(QWidget* parent, const Deployment& d) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Connection manager"));
    dialog.resize(490, 300);
    QFormLayout form(&dialog);
    QComboBox provider, mode, iface, node, flow;
    QLineEdit address, rawId("0x08000123");
    QCheckBox fd;
    QSpinBox baud, port;
    baud.setRange(1, 4000000);
    baud.setValue(115200);
    port.setRange(1, 65535);
    port.setValue(9900);
    for (auto& p : providers())
        provider.addItem(QString::fromStdString(p.name));
    for (auto& i : d.interfaces)
        iface.addItem(QString("%1 · %2").arg(i.id).arg(QString::fromStdString(d.link(i.id).name)),
                      i.id);
    auto nodes = [&] {
        node.clear();
        flow.clear();
        for (const auto& binding : d.bindings)
            if (binding.interface == iface.currentData().toUInt() &&
                d.flow(binding.flow).kind == "SAMPLE")
                flow.addItem(QString::number(binding.flow), binding.flow);
        std::set<NodeIdentity> ids;
        auto i = iface.currentData().toUInt();
        for (auto& b : d.bindings)
            if (b.interface == i) {
                ids.insert(NodeIdentity::from(d.flow(b.flow).source));
                ids.insert(NodeIdentity::from(d.flow(b.flow).destination));
            }
        for (auto& r : d.services)
            if (r.interface == i) {
                ids.insert(NodeIdentity::from(r.source));
                ids.insert(NodeIdentity::from(r.target));
            }
        for (auto n : ids)
            node.addItem(
                QString("%1 / %2 · generation %3").arg(n.domain).arg(n.node).arg(n.generation),
                QVariantList{n.domain, n.node, QVariant::fromValue(qulonglong(n.generation))});
    };
    form.addRow(QObject::tr("Provider"), &provider);
    form.addRow(QObject::tr("Mode"), &mode);
    form.addRow(QObject::tr("Deployment interface"), &iface);
    form.addRow(QObject::tr("Address / device"), &address);
    form.addRow(QObject::tr("Port"), &port);
    form.addRow(QObject::tr("Baud rate"), &baud);
    form.addRow(QObject::tr("CAN FD"), &fd);
    form.addRow(QObject::tr("Local identity"), &node);
    form.addRow(QObject::tr("Authorized raw CAN ID"), &rawId);
    form.addRow(QObject::tr("Authorized SAMPLE flow"), &flow);
    QLabel info;
    info.setWordWrap(true);
    form.addRow(&info);
    auto modes = [&] {
        auto p = provider.currentText();
        auto index = provider.currentIndex();
        if (index < 0)
            return;
        const auto& caps = providers().at(size_t(index));
        auto available = [&](CapabilityKind kind) {
            return configure_send(kind, caps, d, iface.currentData().toUInt()).availability ==
                   CapabilityAvailability::Configurable;
        };
        mode.clear();
        mode.addItem(p == "virtual" ? "Simulator" : p == "replay" ? "Replay" : "Observer");
        if (available(CapabilityKind::RawTransmit))
            mode.addItem("Participant");
        if (available(CapabilityKind::SamplePublish))
            mode.addItem("Participant · SAMPLE");
        form.setRowVisible(&baud, p == "uart");
        form.setRowVisible(&port, p == "udp" || p == "tcp");
        form.setRowVisible(&fd, caps.can_fd && caps.raw_send);
        form.setRowVisible(&address, p != "virtual" && p != "replay");
        address.setText(p == "qtcan"       ? "virtualcan/can0"
                        : p == "socketcan" ? "can0"
                        : p == "uart"      ? ""
                        : p == "udp"       ? "0.0.0.0"
                                           : "127.0.0.1");
        fd.setChecked(false);
    };
    auto role = [&] {
        bool tx = mode.currentText() == "Participant";
        form.setRowVisible(&flow, mode.currentText() == "Participant · SAMPLE");
        form.setRowVisible(&node, tx);
        form.setRowVisible(&rawId, tx);
        info.setText(
            tx ? QObject::tr(
                     "Raw transmission is limited to the selected interface, identity and CAN ID.")
            : mode.currentText() == "Observer"
                ? QObject::tr("Software receive-only. Hardware listen-only status is unknown.")
                : QString());
    };
    QObject::connect(&provider, &QComboBox::currentIndexChanged, &dialog, [&] {
        modes();
        role();
    });
    QObject::connect(&mode, &QComboBox::currentIndexChanged, &dialog, role);
    QObject::connect(&iface, &QComboBox::currentIndexChanged, &dialog, [&] {
        nodes();
        auto selected = mode.currentText();
        auto selectedAddress = address.text();
        auto selectedFd = fd.isChecked();
        modes();
        address.setText(selectedAddress);
        fd.setChecked(selectedFd);
        int match = mode.findText(selected);
        if (match >= 0)
            mode.setCurrentIndex(match);
        role();
    });
    nodes();
    modes();
    role();
    QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form.addRow(&buttons);
    QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return {};
    ConnectionChoice choice;
    choice.provider = provider.currentText();
    choice.mode = mode.currentText();
    choice.source = address.text().trimmed();
    choice.interface = iface.currentData().toUInt();
    choice.fd = fd.isChecked();
    auto p = choice.provider;
    if (p == "qtcan")
        choice.source = "qtcan://" + choice.source + (choice.fd ? "?fd=1" : "");
    else if (p == "udp" || p == "tcp") {
        QUrl url;
        url.setScheme(p);
        url.setHost(choice.source);
        url.setPort(port.value());
        choice.source = url.toString(QUrl::FullyEncoded);
    } else if (p == "uart") {
        QUrl url;
        url.setScheme("uart");
        if (choice.source.startsWith('/'))
            url.setPath(choice.source);
        else
            url.setHost(choice.source);
        url.setQuery("baud=" + QString::number(baud.value()));
        choice.source = url.toString(QUrl::FullyEncoded);
    }
    if (choice.mode == "Participant") {
        if (node.currentIndex() < 0)
            throw std::invalid_argument("No declared local identity on this interface");
        auto n = node.currentData().toList();
        choice.node = {uint16_t(n[0].toUInt()), uint16_t(n[1].toUInt()), n[2].toULongLong()};
        choice.can = number(rawId.text().toStdString());
    }
    if (choice.mode == "Participant · SAMPLE") {
        if (flow.currentIndex() < 0)
            throw std::invalid_argument("No declared SAMPLE on this interface");
        choice.sample = flow.currentData().toUInt();
        choice.node = NodeIdentity::from(d.flow(choice.sample).source);
    }
    return choice;
}
} // namespace ui
