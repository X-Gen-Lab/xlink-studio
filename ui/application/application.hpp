#pragma once
#include "connection.hpp"
#include "studio/application/connection_capability.hpp"
#include "studio/application/session_catalog.hpp"

namespace ui {
// Stable project storage backs editor/presenter references. Sessions own independent snapshots.
class ProjectService {
    studio::Deployment project_ = studio::Deployment::example();
    bool loaded_{};

  public:
    const studio::Deployment& current() const {
        return project_;
    }
    bool loaded() const {
        return loaded_;
    }
    void open(const studio::Path& file) {
        auto candidate = studio::Deployment::load(file);
        studio::Engine check(candidate);
        project_ = std::move(candidate);
        loaded_ = true;
    }
};

// Active send authority is independent of the input currently under inspection.
class ParticipantConnection {
    std::shared_ptr<studio::SessionCatalog> sessions_;
    studio::SessionId active_{};
    studio::InterfaceId interface_{};
    std::optional<uint32_t> sample_;
    std::future<void> closing_;
    std::future<studio::PublicationSummary> publication_;
    std::vector<studio::CapabilityStatus> grants_;

  public:
    explicit ParticipantConnection(std::shared_ptr<studio::SessionCatalog> sessions)
        : sessions_(std::move(sessions)) {}
    studio::SessionId id() const {
        return active_;
    }
    auto sample() const {
        return sample_;
    }
    bool closing() const {
        return closing_.valid();
    }
    bool publishing() const {
        return publication_.valid();
    }
    void open(const studio::Deployment& project, const ConnectionChoice& choice) {
        if (active_ || closing() || publishing())
            throw std::logic_error("Previous Participant operations are still settling");
        studio::PortConfig port{choice.source.toStdString(), project.ingress(choice.interface),
                                studio::PortMode::Participant, choice.node};
        auto id = choice.sample
                      ? sessions_->attachSample(project, port, choice.sample)
                      : sessions_->attachRaw(
                            project, port, {choice.interface, choice.node, choice.can, choice.fd});
        try {
            grants_ = sessions_->host().capabilities(id);
        } catch (...) {
            sessions_->detach(id);
            throw;
        }
        active_ = id;
        interface_ = choice.interface;
        if (choice.sample)
            sample_ = choice.sample;
    }
    const char* unavailable(studio::CapabilityKind kind, bool writable) const {
        return studio::send_constraint(grants_, kind, interface_, writable, publishing());
    }
    void stop() {
        if (!active_)
            return;
        auto id = std::exchange(active_, 0);
        sample_.reset();
        grants_.clear();
        closing_ =
            std::async(std::launch::async, [sessions = sessions_, id] { sessions->detach(id); });
    }
    bool pollClose() {
        if (!closing() || closing_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        closing_.get();
        return true;
    }
    studio::SubmitResult send(const studio::Frame& frame) {
        return sessions_->host().submitRaw(active_, interface_, frame,
                                           studio::transaction_now() + 100000);
    }
    void publish(studio::SamplePublication request) {
        if (publishing())
            throw std::logic_error("A publication is already in progress");
        publication_ = sessions_->host().publish(active_, interface_, std::move(request));
    }
    std::optional<studio::PublicationSummary> pollPublication() {
        if (!publishing() ||
            publication_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return {};
        return publication_.get();
    }
};
} // namespace ui
