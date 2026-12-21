#include "scripted_power.hpp"

namespace mikrobi::host {

using hal::Status;

Status ScriptedPower::measure(hal::Request request,
                              hal::Receiver<hal::PowerState> receiver) noexcept {
    const auto now = clock_.now();
    const auto status = measurements_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        measurements_.newest().work = scripted_work(script.next(), now);
    }
    return status;
}

Status ScriptedPower::set_mode(hal::Request request, hal::PowerMode target,
                               hal::Receiver<hal::Completion> receiver) noexcept {
    const auto now = clock_.now();
    const auto status = transitions_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        transitions_.newest().work = {scripted_work(script.next(), now), target};
    }
    return status;
}

void ScriptedPower::poll() noexcept {
    answer_ready<hal::PowerState>(
        measurements_, clock_, [this](const auto &, hal::PowerState &event) noexcept {
            event = {
                {}, clock_.now(), supply.battery_mv, supply.on_external_power, supply.charging};
            return Status::ok;
        });
    answer_ready<hal::Completion>(transitions_, clock_,
                                  [this](const auto &entry, hal::Completion &) noexcept {
                                      mode_ = entry.work.mode;
                                      return Status::ok;
                                  });
    measurements_.dispatch();
    transitions_.dispatch();
}

void ScriptedPower::cancel(hal::Generation through) noexcept {
    const auto now = clock_.now();
    admission_.retire(through);
    measurements_.cancel(through, now);
    transitions_.cancel(through, now);
}

} // namespace mikrobi::host
