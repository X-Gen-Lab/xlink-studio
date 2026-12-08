#include "documents.hpp"
#include <QApplication>
#include <QJsonArray>
#include <QTabBar>
namespace ui {
Documents::Documents(QWidget* parent) : QSplitter(parent), parking_(std::make_unique<QWidget>()) {
    parking_->hide();
    setChildrenCollapsible(false);
    for (int i = 0; i < 2; ++i) {
        auto* p = panes_[i] = new QTabWidget;
        p->setDocumentMode(true);
        p->setMovable(true);
        p->setTabsClosable(true);
        p->setObjectName(QStringLiteral("documents%1").arg(i));
        addWidget(p);
        connect(p, &QTabWidget::tabCloseRequested, this, [this, i](int n) { park(i, n); });
        connect(p, &QTabWidget::currentChanged, this, [this, i](int n) {
            if (n >= 0) {
                active_ = i;
                if (selected)
                    selected(current());
            }
        });
    }
    panes_[1]->hide();
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        if (!now)
            return;
        for (int i = 0; i < 2; ++i)
            if (panes_[i]->isAncestorOf(now) && i != active_) {
                active_ = i;
                if (selected)
                    selected(current());
            }
    });
}
void Documents::add(QString id, QString title, QWidget* w) {
    w->setParent(parking_.get());
    w->setProperty("documentId", id);
    documents_.insert(id, {title.replace("&", "&&"), w});
}
void Documents::openScoped(const QString& id, QString title, std::function<QWidget*()> create) {
    if (!documents_.contains(id)) {
        if (std::count_if(documents_.cbegin(), documents_.cend(),
                          [](const auto& d) { return d.scoped; }) >= 16)
            throw std::runtime_error("Close an existing session document before opening another.");
        add(id, std::move(title), create());
        documents_[id].scoped = true;
    }
    open(id);
}
void Documents::closeScoped() {
    for (int p = 0; p < 2; ++p)
        for (int i = panes_[p]->count() - 1; i >= 0; --i)
            if (documents_.value(panes_[p]->widget(i)->property("documentId").toString()).scoped)
                park(p, i);
}
int Documents::paneOf(QWidget* w) const {
    for (int i = 0; i < 2; ++i)
        if (panes_[i]->indexOf(w) >= 0)
            return i;
    return -1;
}
QString Documents::current() const {
    auto* w = panes_[active_]->currentWidget();
    return w ? w->property("documentId").toString() : QString();
}
void Documents::open(const QString& id) {
    const auto it = documents_.constFind(id);
    if (it == documents_.cend())
        return;
    int i = paneOf(it->widget);
    if (i < 0) {
        i = active_;
        panes_[i]->addTab(it->widget, it->title);
    }
    active_ = i;
    panes_[i]->show();
    panes_[i]->setCurrentWidget(it->widget);
    if (selected)
        selected(id);
}
void Documents::park(int i, int n) {
    auto* w = panes_[i]->widget(n);
    if (!w)
        return;
    panes_[i]->removeTab(n);
    auto id = w->property("documentId").toString();
    if (documents_.value(id).scoped) {
        documents_.remove(id);
        w->deleteLater();
    } else {
        w->setParent(parking_.get());
        w->hide();
    }
    if (!panes_[i]->count() && panes_[1 - i]->count()) {
        panes_[i]->hide();
        active_ = 1 - i;
    }
    if (selected)
        selected(current());
}
void Documents::split(Qt::Orientation o) {
    if (current().isEmpty())
        return;
    setOrientation(o);
    int from = active_, to = 1 - from;
    auto* view = panes_[from]->currentWidget();
    QString id = current();
    panes_[from]->removeTab(panes_[from]->indexOf(view));
    active_ = to;
    panes_[to]->addTab(view, documents_[id].title);
    panes_[to]->setCurrentWidget(view);
    panes_[to]->show();
    panes_[from]->show();
    if (!panes_[from]->count()) {
        for (auto it = documents_.cbegin(); it != documents_.cend(); ++it)
            if (it.key() != id && paneOf(it->widget) < 0) {
                panes_[from]->addTab(it->widget, it->title);
                break;
            }
    }
    active_ = to;
    setSizes({1, 1});
    if (selected)
        selected(id);
}
void Documents::next() {
    auto* p = panes_[active_];
    if (p->count() > 1)
        p->setCurrentIndex((p->currentIndex() + 1) % p->count());
    else if (panes_[1 - active_]->count()) {
        active_ = 1 - active_;
        open(current());
    }
}
QJsonObject Documents::layoutState() const {
    QJsonArray panes;
    for (auto* p : panes_) {
        QJsonArray ids;
        int index = 0;
        for (int j = 0; j < p->count(); ++j) {
            auto id = p->widget(j)->property("documentId").toString();
            if (documents_.value(id).scoped)
                continue;
            if (j == p->currentIndex())
                index = ids.size();
            ids.append(id);
        }
        panes.append(QJsonObject{{"ids", ids}, {"index", index}});
    }
    const auto widths = sizes();
    return {{"panes", panes},
            {"active", active_},
            {"vertical", orientation() == Qt::Vertical},
            {"sizes", QJsonArray{widths.value(0), widths.value(1)}}};
}
void Documents::restore(const QJsonObject& state) {
    const auto list = state["panes"].toArray();
    if (list.size() != 2)
        return;
    for (int i = 0; i < 2; ++i)
        while (panes_[i]->count())
            park(i, 0);
    setOrientation(state["vertical"].toBool() ? Qt::Vertical : Qt::Horizontal);
    for (int i = 0; i < 2; ++i) {
        auto obj = list.at(i).toObject();
        for (auto id : obj["ids"].toArray()) {
            auto it = documents_.constFind(id.toString());
            if (it != documents_.cend() && paneOf(it->widget) < 0)
                panes_[i]->addTab(it->widget, it->title);
        }
        panes_[i]->setCurrentIndex(obj["index"].toInt());
        panes_[i]->setVisible(panes_[i]->count() > 0);
    }
    active_ = state["active"].toInt() == 1 ? 1 : 0;
    if (!panes_[active_]->count())
        active_ = panes_[1 - active_]->count() ? 1 - active_ : 0;
    panes_[active_]->show();
    auto widths = state["sizes"].toArray();
    if (widths.size() == 2)
        setSizes({widths[0].toInt(), widths[1].toInt()});
    if (selected)
        selected(current());
}
} // namespace ui
