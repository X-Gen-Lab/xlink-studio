#pragma once
#include <QJsonObject>
#include <QMap>
#include <QSplitter>
#include <QTabWidget>
#include <functional>
#include <memory>

namespace ui {
class Documents final : public QSplitter {
    struct Document {
        QString title;
        QWidget* widget;
        bool scoped{};
    };
    QMap<QString, Document> documents_;
    QTabWidget* panes_[2];
    std::unique_ptr<QWidget> parking_;
    int active_{};
    int paneOf(QWidget*) const;
    void park(int pane, int index);

  public:
    explicit Documents(QWidget* parent = nullptr);
    void add(QString id, QString title, QWidget* view);
    void open(const QString& id);
    void openScoped(const QString& id, QString title, std::function<QWidget*()> create);
    void closeScoped();
    void split(Qt::Orientation);
    void next();
    QString current() const;
    QJsonObject layoutState() const;
    void restore(const QJsonObject&);
    std::function<void(QString)> selected;
};
} // namespace ui
