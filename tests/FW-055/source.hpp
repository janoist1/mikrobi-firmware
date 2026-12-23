#ifndef MIKROBI_TESTS_FW055_SOURCE_HPP
#define MIKROBI_TESTS_FW055_SOURCE_HPP

#include <deque>

#include "mikrobi/tls/time_keeper.hpp"

namespace mikrobi::test {

// A time source that answers only what the test says.
struct Source final : tls::TimeSource {
    std::deque<std::int64_t> answers;
    int asked = 0;
    bool works = true;

    bool ask() noexcept override {
        ++asked;
        return works;
    }
    bool answer(hal::WallTime &utc) noexcept override {
        if (answers.empty()) {
            return false;
        }
        utc.unix_us = answers.front();
        answers.pop_front();
        return true;
    }
};

} // namespace mikrobi::test

#endif
