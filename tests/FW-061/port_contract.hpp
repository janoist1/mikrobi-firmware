#ifndef MIKROBI_TESTS_FW061_PORT_CONTRACT_HPP
#define MIKROBI_TESTS_FW061_PORT_CONTRACT_HPP

#include <cstdint>
#include <functional>
#include <vector>

#include <doctest.h>

#include "mikrobi/hal/types.hpp"

namespace mikrobi::test {

// What the AsyncPort contract needs from any adapter. It knows HAL types only, so a fake, the
// host port or a device port on a controlled clock can all supply it.
struct PortUnderTest {
    hal::AsyncPort *port = nullptr;
    std::function<hal::MonotonicTime()> now;
    std::function<void(std::uint64_t us)> advance;
    // Submit one valid operation that succeeds if left alone. It appends its terminal result to
    // `results` and always uses the same buffer.
    std::function<hal::Status(hal::Request)> submit;
    std::vector<hal::Completion> results;
    // Whether the core owns that buffer. Null for operations without one.
    std::function<bool()> owns_buffer;
    int drain_polls = 64;

    hal::Request request(std::uint64_t generation, std::uint64_t sequence,
                         std::uint64_t timeout_us = 1'000'000) const {
        return {{{generation}, sequence}, {{now().us + timeout_us}}};
    }
    // Poll past the point where the operation must have ended, so a second callback shows up.
    void drain() const {
        for (int poll = 0; poll < drain_polls; ++poll) {
            port->poll();
        }
    }
};

inline void check_ended_once(const PortUnderTest &test, std::size_t before, hal::Operation id,
                             hal::Status status) {
    REQUIRE(test.results.size() == before + 1);
    CHECK(test.results.back().operation == id);
    CHECK(test.results.back().status == status);
    CHECK((!test.owns_buffer || test.owns_buffer()));
}

// Run on a fresh port. It retires generations 1 and 2.
inline void check_async_port(PortUnderTest &test) {
    // Rejections keep the buffer and emit nothing.
    CHECK(test.submit(test.request(0, 1)) == hal::Status::invalid);
    CHECK(test.submit(test.request(1, 0)) == hal::Status::invalid);
    CHECK(test.submit(test.request(1, 1, 0)) == hal::Status::timed_out);
    test.drain();
    CHECK(test.results.empty());
    CHECK((!test.owns_buffer || test.owns_buffer()));

    const auto accept = [&test](hal::Request request) {
        const auto before = test.results.size();
        REQUIRE(test.submit(request) == hal::Status::ok);
        CHECK(test.results.size() == before); // Only poll dispatches.
        CHECK((!test.owns_buffer || !test.owns_buffer()));
        return before;
    };
    auto request = test.request(1, 1);
    auto before = accept(request);
    test.drain();
    check_ended_once(test, before, request.operation, hal::Status::ok);

    // Due at equality.
    request = test.request(1, 2, 100);
    before = accept(request);
    test.advance(100);
    test.drain();
    check_ended_once(test, before, request.operation, hal::Status::timed_out);

    // Cancel is idempotent, returns the buffer through the callback and fences the generation.
    request = test.request(1, 3);
    before = accept(request);
    test.port->cancel({1});
    test.port->cancel({1});
    CHECK(test.results.size() == before);
    test.drain();
    check_ended_once(test, before, request.operation, hal::Status::cancelled);
    CHECK(test.submit(test.request(1, 4)) == hal::Status::stale);

    // Work that is already due when the cancel observes it timed out.
    request = test.request(2, 1, 100);
    before = accept(request);
    test.advance(100);
    test.port->cancel({2});
    test.drain();
    check_ended_once(test, before, request.operation, hal::Status::timed_out);

    request = test.request(3, 1);
    before = accept(request);
    test.drain();
    check_ended_once(test, before, request.operation, hal::Status::ok);
}

} // namespace mikrobi::test

#endif
