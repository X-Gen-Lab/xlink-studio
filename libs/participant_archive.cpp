#include "participant_archive.hpp"
namespace studio {
ParticipantArchive::ParticipantArchive(const Path& dir, const Deployment& d)
    : raw_(dir, d, "participant"), events_(dir / "events.xevt", std::ios::binary),
      session_(read_json(dir / "manifest.json").at("session_id")),
      digest_(content_digest(d.document)) {
    events_.exceptions(std::ios::badbit | std::ios::failbit);
    worker_ = std::thread([this] { run(); });
}
ParticipantArchive::~ParticipantArchive() {
    if (worker_.joinable()) {
        try {
            finish(false);
        } catch (...) {
        }
    }
}
void ParticipantArchive::offer(Entry entry) {
    std::lock_guard lock(mutex_);
    if (error_)
        std::rethrow_exception(error_);
    if (stopping_ || pending_.size() >= 4096)
        throw std::runtime_error("Participant archive queue exhausted or closed");
    pending_.push_back(std::move(entry));
    changed_.notify_one();
}
void ParticipantArchive::event(std::string kind, uint64_t us, Json detail) {
    offer(Json{{"format", 1},
               {"session", session_},
               {"deployment_digest", digest_},
               {"origin", "local_runtime"},
               {"kind", std::move(kind)},
               {"host_monotonic_us", us},
               {"evidence", std::move(detail)}});
}
void ParticipantArchive::run() noexcept {
    try {
        for (;;) {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [&] { return stopping_ || !pending_.empty(); });
            if (pending_.empty())
                break;
            auto entry = std::move(pending_.front());
            pending_.pop_front();
            lock.unlock();
            if (auto* f = std::get_if<Frame>(&entry))
                raw_.append(std::move(*f));
            else
                events_ << std::get<Json>(entry).dump() << '\n';
        }
        events_.close();
    } catch (...) {
        std::lock_guard lock(mutex_);
        error_ = std::current_exception();
    }
}
void ParticipantArchive::finish(bool complete) {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        changed_.notify_one();
    }
    worker_.join();
    if (error_)
        std::rethrow_exception(error_);
    if (complete)
        raw_.finish();
}
} // namespace studio
