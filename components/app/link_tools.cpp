// The calls of the server to the robot itself. They belong to the session and to no turn.
#include "mikrobi/app/link.hpp"

namespace mikrobi::app {

// The codec lets a call through only if the tools were agreed on.
void Link::take_call(const wire::Event *event) noexcept {
    if (event != nullptr && tools_ != nullptr) {
        tools_->call(std::get<wire::Call>(event->body), client_.received_at(), now());
    }
}

void Link::serve_tools() noexcept {
    if (tools_ == nullptr) {
        return;
    }
    tools_->poll(now());
    if (!writable() || !caps_.contains("tools")) {
        return;
    }
    if (!announced_) {
        announced_ = true;
        send(wss::Kind::control, {sid_, 0, 0, wire::Capabilities{1, tools::Registry::names()}});
    } else if (const auto *result = tools_->front()) {
        note("tool_result", 0, 0, result->status == "ok" ? 1 : 0);
        send(wss::Kind::control, {sid_, 0, 0, *result});
        tools_->pop();
    }
}

} // namespace mikrobi::app
