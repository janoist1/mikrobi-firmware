#ifndef MIKROBI_TESTS_FW024_MEMORY_RECORDS_HPP
#define MIKROBI_TESTS_FW024_MEMORY_RECORDS_HPP

#include <algorithm>
#include <map>
#include <vector>

#include "mikrobi/hal/monotonic_clock.hpp"
#include "mikrobi/store/record_storage.hpp"

namespace mikrobi::test {

// A synthetic store that outlives the robot.
struct MemoryRecords final : store::Records {
    hal::Status read(hal::RecordKey key, std::uint8_t *output, std::size_t capacity,
                     std::size_t &size) noexcept override {
        ++reads;
        if (broken != hal::Status::ok) {
            return broken;
        }
        const auto found = kept.find(key.value);
        if (found == kept.end()) {
            return hal::Status::not_found;
        }
        if (found->second.size() > capacity) {
            return hal::Status::no_space;
        }
        std::copy(found->second.begin(), found->second.end(), output);
        size = found->second.size();
        return hal::Status::ok;
    }
    hal::Status write(hal::RecordKey key, const std::uint8_t *input,
                      std::size_t size) noexcept override {
        ++writes;
        if (full) {
            return hal::Status::no_space;
        }
        kept[key.value].assign(input, input + size);
        return hal::Status::ok;
    }

    std::map<std::uint32_t, std::vector<std::uint8_t>> kept;
    hal::Status broken = hal::Status::ok; // Of every read.
    bool full = false;
    int reads = 0, writes = 0;
};

struct ManualClock final : hal::MonotonicClock {
    hal::MonotonicTime now() const noexcept override { return {us}; }
    std::uint64_t us = 1000;
};

} // namespace mikrobi::test

#endif
