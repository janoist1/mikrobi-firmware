#ifndef MIKROBI_TEST_LEASE_FIXTURES_HPP
#define MIKROBI_TEST_LEASE_FIXTURES_HPP

#include "mikrobi/resources/lease_owner.hpp"

namespace resource_test {

using namespace mikrobi::resources;

constexpr std::uint32_t kib = 1024;
constexpr std::uint32_t min_cpu_headroom_us = 200;
constexpr Capabilities healthy{140 * kib, 80 * kib, 68 * kib, 2 * 1024 * kib, RadioState::connected,
                               900};
constexpr LeaseRequest request(Resource resource) {
    return {resource,
            LeaseUse::optional,
            {50 * kib, 24 * kib, 30 * kib, 38 * kib, 1024 * kib},
            {100},
            {{2'000'000}}};
}

} // namespace resource_test

#endif
