#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <thread>

#include "gate_smoke.hpp"

TEST_CASE("positive values are admitted") { CHECK(mikrobi::gate_smoke::positive(1) == 1); }

TEST_CASE("zero is rejected") { CHECK(mikrobi::gate_smoke::positive(0) == 0); }

TEST_CASE("portable calls can overlap on host threads") {
    int positive = 0;
    int zero = 1;
    std::thread a([&] { positive = mikrobi::gate_smoke::positive(1); });
    std::thread b([&] { zero = mikrobi::gate_smoke::positive(0); });
    a.join();
    b.join();
    CHECK(positive == 1);
    CHECK(zero == 0);
}
