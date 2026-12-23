#ifndef MIKROBI_TESTS_FW055_RADIO_HPP
#define MIKROBI_TESTS_FW055_RADIO_HPP

#include <algorithm>
#include <deque>
#include <string>
#include <vector>

#include "clocks.hpp"
#include "mikrobi/link/link.hpp"

namespace mikrobi::test {

using link::Event;
using Owner = link::Link;
using link::Loss;
using link::State;
using Kind = Event::Kind;

// A radio that does only what the test says. It records what the link asks for.
struct Radio final : link::Driver {
    std::vector<std::string> joined; // Network names, in order.
    std::deque<Event> events;
    std::uint32_t attempt = 0;
    int disconnects = 0;
    bool accepts = true;
    std::uint32_t roll = 0;

    bool connect(const link::Network &network, std::uint32_t id) noexcept override {
        joined.emplace_back(network.ssid.data());
        attempt = id;
        return accepts;
    }
    void disconnect() noexcept override { ++disconnects; }
    bool next(Event &event) noexcept override {
        if (events.empty()) {
            return false;
        }
        event = events.front();
        events.pop_front();
        return true;
    }
    std::uint32_t entropy() noexcept override { return roll; }
};

inline link::Networks networks(const std::vector<std::string> &names) {
    link::Networks result;
    for (const auto &name : names) {
        std::copy(name.begin(), name.end(), result.items.at(result.size++).ssid.begin());
    }
    return result;
}

struct Station {
    explicit Station(const std::vector<std::string> &names = {"a"}) : saved(networks(names)) {}

    void say(Kind kind, Loss loss = Loss::none) { say_for(radio.attempt, kind, loss); }
    void say_for(std::uint32_t attempt, Kind kind, Loss loss = Loss::none) {
        radio.events.push_back({kind, attempt, loss});
        link.poll();
    }
    void pass(std::uint64_t us) {
        clock.advance(us);
        link.poll();
    }
    // Until the timer of the link, and how long that was.
    std::uint64_t sleep() {
        const auto us = link.next_due() - clock.now().us;
        pass(us);
        return us;
    }
    void go_online() {
        link.start();
        link.poll();
        say(Kind::address);
    }

    link::Networks saved;
    host::SteppedClock clock;
    Radio radio;
    Owner link{radio, clock, saved};
};

} // namespace mikrobi::test

#endif
