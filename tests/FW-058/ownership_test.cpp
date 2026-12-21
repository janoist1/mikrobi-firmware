#include <doctest.h>

#include <deque>
#include <optional>
#include <random>

#include "fakes/audio.hpp"

namespace {
using namespace mikrobi::hal;
using namespace mikrobi::test;

struct Loan {
    Request request{};
    std::optional<Status> terminal;
};

// Independent oracle: one record per pool slot and an output expectation per poll.
struct Model {
    std::array<std::optional<Loan>, 2> loans{};
    std::array<std::optional<Operation>, 2> retired{};
    std::deque<std::uint16_t> submitted{};
    std::uint64_t generation = 1;
    std::uint64_t sequence = 0;
    std::uint64_t time = 0;

    Status outcome(const Loan &loan, Status within_deadline) const {
        return time >= loan.request.deadline.at.us ? Status::timed_out : within_deadline;
    }

    void cancel() {
        for (auto &loan : loans) {
            if (loan) {
                auto &active = loan.value();
                if (!active.terminal) {
                    active.terminal = outcome(active, Status::cancelled);
                }
            }
        }
        ++generation;
        sequence = 0;
    }
};

enum class Action { submit, complete, fail, time, cancel, late, poll, count };

void tick(Action action, std::uint16_t slot, Model &model, AudioFixture &fixture) {
    auto &loan = model.loans.at(slot);
    switch (action) {
    case Action::submit:
        if (!loan) {
            auto next = make_request(model.generation, ++model.sequence, model.time + 3);
            REQUIRE(fixture.submit(next, slot) == Status::ok);
            loan = Loan{next, {}};
            model.submitted.push_back(slot);
        }
        break;
    case Action::complete:
    case Action::fail:
        if (loan && !loan->terminal) {
            const auto outcome = action == Action::complete ? Status::ok : Status::io_error;
            fixture.capture.complete(loan->request.operation, {42}, outcome);
            loan->terminal = model.outcome(*loan, outcome);
        }
        break;
    case Action::time:
        fixture.clock.set(++model.time);
        break;
    case Action::cancel:
        fixture.capture.cancel({model.generation});
        model.cancel();
        break;
    case Action::late:
        if (model.retired.at(slot)) {
            fixture.capture.late_completion(*model.retired.at(slot));
        }
        break;
    case Action::poll:
    case Action::count:
        break;
    }
}

void poll_and_compare(Model &model, AudioFixture &fixture) {
    fixture.capture.poll();
    std::size_t expected_count = 0;
    while (!model.submitted.empty()) {
        const auto slot = model.submitted.front();
        auto &loan = model.loans.at(slot).value();
        if (!loan.terminal && model.time < loan.request.deadline.at.us) {
            break;
        }
        REQUIRE(expected_count < fixture.events.count);
        const auto &event = fixture.events.values.at(expected_count);
        const auto result = loan.terminal.value_or(Status::timed_out);
        CHECK(event.transfer.result.operation == loan.request.operation);
        CHECK(event.transfer.buffer == fixture.pool.buffer(slot).handle);
        CHECK(event.transfer.result.status == result);
        CHECK(event.transfer.bytes == (result == Status::ok ? fixture.pool.buffer(slot).bytes : 0));
        model.retired.at(slot) = loan.request.operation;
        model.loans.at(slot).reset();
        model.submitted.pop_front();
        ++expected_count;
    }
    CHECK(fixture.events.count == expected_count);
    fixture.events.count = 0;
}

} // namespace

TEST_CASE("seeded buffer ownership agrees with the reference model") {
    constexpr auto seed = 0x058cafeU;
    CAPTURE(seed);
    std::mt19937 random(seed);
    AudioFixture fixture;
    Model model;
    for (int step = 0; step < 5000; ++step) {
        const auto slot = static_cast<std::uint16_t>(random() % model.loans.size());
        const auto action = static_cast<Action>(random() % static_cast<unsigned>(Action::count));
        CAPTURE(step);
        CAPTURE(slot);
        CHECK(fixture.events.count == 0);
        tick(action, slot, model, fixture);
        CHECK(fixture.events.count == 0);
        if (action == Action::poll) {
            poll_and_compare(model, fixture);
        }
        for (std::uint16_t i = 0; i < model.loans.size(); ++i) {
            CHECK(fixture.pool.owned_by_core(i) == !model.loans.at(i).has_value());
        }
    }
    fixture.capture.cancel({model.generation});
    model.cancel();
    poll_and_compare(model, fixture);
    CHECK(fixture.pool.owned_by_core(0));
    CHECK(fixture.pool.owned_by_core(1));
}
