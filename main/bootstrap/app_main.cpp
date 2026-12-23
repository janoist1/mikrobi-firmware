#include <cstdlib>
#include <new>

#include "gate_smoke.hpp"
#include "home_network.hpp"
#include "mikrobi/audio/history.hpp"
#include "mikrobi/audio/playout.hpp"
#include "mikrobi/board/selected.hpp"
#include "mikrobi/diagnostics/command.hpp"
#include "mikrobi/diagnostics/report.hpp"
#include "mikrobi/dsp/front_end.hpp"
#include "mikrobi/hal/types.hpp"
#include "mikrobi/net/built_server.hpp"
#include "mikrobi/opus/codec.hpp"
#include "mikrobi/resources/lease_owner.hpp"
#include "mikrobi/session/limits.hpp"
#include "mikrobi/session/turn.hpp"
#include "mikrobi/store/store.hpp"
#include "mikrobi/ui/boot.hpp"
#include "mikrobi/ui/eyes_display.hpp"
#include "mikrobi/wire/event.hpp"
#include "mikrobi/wire/streams.hpp"
#include "mikrobi/wss/client.hpp"
#include "native_diagnostics.hpp"

namespace {
using namespace mikrobi;

// A volatile read happens at run time, so the linker has to keep what the entry reaches.
template <auto Entry> const volatile auto root = Entry;

template <auto... Entries> bool linked() noexcept { return (... && (root<Entries> != nullptr)); }

// A constructor has no address. The server is an argument, so the code behind it stays in the image
// of a build without one.
void make_network(void *place, const hal::MonotonicClock &clock, host::BufferPool &pool) {
    new (place) net::HomeNetwork(clock, pool, net::built_server);
}

// Nothing runs the core before the adapters exist. These entry points keep every portable source
// in the image, which tools/build/t25s.py checks. FW-067 replaces them.
bool core_linked() noexcept {
    return linked<&gate_smoke::positive, &hal::duration_us>() &&
           linked<&audio::History::push, &audio::History::read, &audio::History::wake,
                  &audio::History::resume, &audio::History::playback, &audio::History::drain,
                  &audio::History::fence>() &&
           linked<&audio::Playout::begin, &audio::Playout::packet, &audio::Playout::end,
                  &audio::Playout::poll, &audio::Playout::report, &audio::Playout::cancel,
                  &audio::Playout::cancelled>() &&
           linked<&diag::CommandLine::push, &diag::Journal::poll,
                  static_cast<void (*)(const diag::Output &, const diag::Journal &,
                                       std::uint32_t) noexcept>(&diag::report)>() &&
           linked<static_cast<hal::Status (dsp::FrontEnd::*)(
                      hal::SamplePosition, const dsp::Capture24 &, dsp::Frame &) noexcept>(
                      &dsp::FrontEnd::process),
                  &dsp::FrontEnd::drop>() &&
           linked<&opus::Codec::open, &opus::Codec::upload, &opus::Codec::finish,
                  &opus::Codec::download, &opus::Codec::step, &opus::Codec::cancel>() &&
           linked<&resources::LeaseOwner::try_claim, &resources::LeaseOwner::stop,
                  &resources::LeaseOwner::release>() &&
           linked<&session::Turn::step, &session::Turn::next_deadline,
                  &session::Limits::expired>() &&
           linked<&store::Store::load, &store::Store::save, &store::Store::poll>() &&
           linked<&ui::BootDisplay::show, &ui::BootDisplay::poll, &ui::EyesDisplay::show,
                  &ui::EyesDisplay::poll>() &&
           linked<&wire::Codec::decode, &wire::Codec::encode, &wire::select, &wire::confirm,
                  &wire::Streams::open, &wire::Streams::packet, &wire::Streams::end>() &&
           linked<&wss::Client::start, &wss::Client::poll, &wss::Client::enqueue,
                  &wss::Client::abort, &wss::Client::stop>() &&
           linked<&net::HomeNetwork::start, &net::HomeNetwork::poll, &net::HomeNetwork::ready,
                  &make_network>();
}

// The eyes follow the panel of the selected board, which has to suit them.
namespace display = board::selected::display;
static_assert(ui::supported({display::width, display::height}));
} // namespace

// Returning ends the main task. The developer profile keeps its console.
extern "C" void app_main() {
    if (!core_linked()) {
        std::abort();
    }
    diagnostics::start();
}
