#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildSessions() {
    auto rep = page("replay", tr("离线回放"));
    rep->addWidget(button("打开会话目录…", [&] { open_replay(); }));
    rate_ = new QComboBox;
    rate_->addItems({"1×", "2×", "4×", "8×"});
    connect(rate_, &QComboBox::currentIndexChanged, this, [&](int i) { runner_->speed = 1u << i; });
    rep->addWidget(rate_);
    rep->addWidget(button("暂停 / 继续", [&] {
        if (source_ == "replay")
            runner_->paused = !runner_->paused.load();
    }));
    rep->addWidget(button("单步", [&] {
        if (source_ == "replay") {
            runner_->paused = true;
            ++runner_->steps;
        }
    }));
    seek_ = new QSpinBox;
    seek_->setRange(0, INT_MAX);
    seek_->setSuffix(" ms");
    rep->addWidget(seek_);
    rep->addWidget(button("重建状态并定位", [&] {
        if (!replay_.empty()) {
            Replay r(replay_);
            launch("replay", r.deployment(), {}, uint64_t(seek_->value()) * 1000);
        }
    }));
    session_list_ =
        tree({tr("Session"), tr("Mode"), tr("Source"), tr("State"), tr("Received"), tr("Dropped")});
    session_list_->setObjectName("sessionCatalog");
    rep->addWidget(session_list_);
}

} // namespace ui
