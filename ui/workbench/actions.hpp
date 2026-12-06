#pragma once
#include <QtWidgets>
#include <functional>
namespace ui {
class ActionRegistry {
    QWidget* host_;
    QList<QAction*> actions_;

  public:
    explicit ActionRegistry(QWidget* host) : host_(host) {}
    QAction* add(QString title, QKeySequence shortcut, std::function<void()> command) {
        auto* a = new QAction(title, host_);
        a->setShortcut(shortcut);
        host_->addAction(a);
        QObject::connect(a, &QAction::triggered, host_,
                         [command = std::move(command)] { command(); });
        actions_.append(a);
        return a;
    }
    void palette() {
        QStringList names;
        for (auto* action : actions_)
            if (action->isEnabled())
                names << action->text();
        names.sort();
        bool ok = false;
        auto choice = QInputDialog::getItem(host_, QObject::tr("Commands"), QObject::tr("Command"),
                                            names, 0, true, &ok);
        if (ok)
            for (auto* a : actions_)
                if (a->text() == choice && a->isEnabled()) {
                    a->trigger();
                    break;
                }
    }
};
} // namespace ui
