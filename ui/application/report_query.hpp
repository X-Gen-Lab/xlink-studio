#pragma once
#include <QCoreApplication>
#include <QProcess>
#include <functional>
#include <optional>
namespace ui {
// Latest request wins. Cancellation and process exit can arrive in either order on Windows.
class ReportQuery final : public QObject {
    QProcess worker_;
    uint64_t revision_{}, running_{};
    std::optional<QStringList> waiting_;
    void start() {
        if (worker_.state() != QProcess::NotRunning || !waiting_)
            return;
        auto args = std::move(*waiting_);
        waiting_.reset();
        running_ = revision_;
        QString cli = QCoreApplication::applicationDirPath() + "/xlink-cli";
#ifdef Q_OS_WIN
        cli += ".exe";
#endif
        worker_.start(cli, args);
    }

  public:
    std::function<void(bool, QString)> display;
    explicit ReportQuery(QObject* parent) : QObject(parent) {
        connect(&worker_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
            auto out = worker_.readAllStandardOutput();
            auto err = worker_.readAllStandardError();
            bool ok =
                (code == 0 || (code == 3 && !out.isEmpty())) && status == QProcess::NormalExit;
            if (running_ == revision_ && display)
                display(ok, QString::fromUtf8(ok ? out : err));
            start();
        });
        connect(&worker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                if (running_ == revision_ && display)
                    display(false, worker_.errorString());
                start();
            }
        });
    }
    ~ReportQuery() override {
        worker_.disconnect(this);
        worker_.kill();
    }
    void cancel() {
        ++revision_;
        waiting_.reset();
        if (worker_.state() != QProcess::NotRunning)
            worker_.kill();
    }
    void run(QStringList args) {
        cancel();
        waiting_ = std::move(args);
        start();
    }
};
} // namespace ui
