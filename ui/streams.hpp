#pragma once
#include "studio/application/session_catalog.hpp"
#include <QWidget>
class QComboBox;
class QCheckBox;
class QLineEdit;
class QPlainTextEdit;
class QLabel;
class QPushButton;
class QProgressBar;
namespace ui {
class StreamPresenter {
    std::shared_ptr<studio::SessionCatalog> sessions_;
    studio::SessionId session_{};
    uint64_t transfer_{};
    std::future<uint64_t> pending_;
    std::future<void> closing_;

  public:
    explicit StreamPresenter(std::shared_ptr<studio::SessionCatalog> sessions)
        : sessions_(std::move(sessions)) {}
    void open(const studio::Deployment&, uint32_t, bool, const std::string&, const std::string&,
              const studio::Path&);
    void start(uint32_t, studio::TransferRequest);
    bool connected() const {
        return session_ != 0;
    }
    bool pending() const {
        return pending_.valid() || closing_.valid();
    }
    void poll();
    bool tracking() const {
        return transfer_ != 0;
    }
    studio::TransferSnapshot snapshot();
    void pause(bool);
    void cancel();
    void close();
};
class StreamWorkspace final : public QWidget {
    const studio::Deployment& deployment_;
    StreamPresenter presenter_;
    studio::Path store_;
    QComboBox *service_, *role_;
    QCheckBox* prepare_;
    QLineEdit *port_, *isolation_, *authorization_, *file_, *manifest_, *incoming_, *checkpoint_;
    QPlainTextEdit *descriptor_, *detail_;
    QLabel *status_, *progress_label_;
    QProgressBar* progress_;
    std::array<QProgressBar*, 4> evidence_{};
    QPushButton *connect_, *start_, *pause_, *cancel_, *save_;
    std::future<studio::ObjectDescriptor> hash_;
    std::future<void> export_;
    bool paused_{};
    void refresh();
    void controls();

  public:
    explicit StreamWorkspace(const studio::Deployment&, std::shared_ptr<studio::SessionCatalog>,
                             studio::Path store = {});
    void projectChanged();
    bool quiesce() {
        presenter_.close();
        return !presenter_.pending() && !hash_.valid() && !export_.valid();
    }
};
} // namespace ui
