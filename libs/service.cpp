#include "studio/host.hpp"
namespace studio {
Session::Session(Deployment d, Observe sink, Recorder* recorder)
    : engine_(std::move(d)), observe_(std::move(sink)), recorder_(recorder) {}
void Session::advance(uint64_t us) {
    for (auto& event : engine_.advance(us))
        observe_(event);
}
void Session::process(Frame raw) {
    raw.id = ++id_;
    if (recorder_) {
        if (!raw.ingress.interface && !raw.ingress.link_generation && !(raw.flags & Tick))
            raw.ingress = engine_.deployment().resolve(raw.ingress);
        recorder_->append(raw);
    }
    advance(raw.us);
    auto event = engine_.ingest(raw);
    if (!(raw.flags & Tick))
        observe_(event);
}
} // namespace studio
