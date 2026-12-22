#ifndef MIKROBI_TESTS_FW061_ALLOCATION_HPP
#define MIKROBI_TESTS_FW061_ALLOCATION_HPP

#include <cstddef>

namespace mikrobi::test {

// allocation.cpp replaces or wraps the global operator new of the test program.
std::size_t allocation_count() noexcept;

// Fail one allocation after `successes` more. Destruction disarms it.
class FailedAllocation {
  public:
    explicit FailedAllocation(int successes) noexcept;
    ~FailedAllocation();
    FailedAllocation(const FailedAllocation &) = delete;
    FailedAllocation &operator=(const FailedAllocation &) = delete;
};

} // namespace mikrobi::test

#endif
