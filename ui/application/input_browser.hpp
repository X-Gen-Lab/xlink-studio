#pragma once
#include "studio/application/session_catalog.hpp"

namespace ui {
class InputBrowser {
    std::shared_ptr<studio::SessionCatalog> sessions_;
    studio::InputView view_;

  public:
    explicit InputBrowser(std::shared_ptr<studio::SessionCatalog> sessions)
        : sessions_(std::move(sessions)) {
        offline();
    }
    const studio::InputView& view() const {
        return view_;
    }
    void select(const studio::InputView& input) {
        view_ = input;
    }
    void offline(std::string participant = {}, std::string port = {}) {
        view_ = {std::move(participant),
                 std::move(port),
                 {},
                 std::make_shared<studio::InputRunner>(),
                 {}};
    }
    studio::InputView open(const studio::Deployment& project, const std::string& source,
                           studio::Simulation sim, uint64_t seek, studio::IngressIdentity ingress,
                           const studio::Path& archive) {
        bool replay = source == "replay";
        auto recording = replay ? studio::Path{} : sessions_->pendingCapture();
        bool replace = replay && view_.source == "replay" && view_.archive == archive;
        auto started =
            sessions_->startInput(project, source, archive, recording, sim, seek, ingress);
        if (replace)
            view_.worker->requestStop();
        return {started.first, source, std::make_shared<const studio::Deployment>(project),
                started.second, replay ? archive : recording};
    }
};
} // namespace ui
