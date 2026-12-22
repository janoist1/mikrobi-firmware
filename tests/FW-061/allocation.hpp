#ifndef MIKROBI_TESTS_FW061_ALLOCATION_HPP
#define MIKROBI_TESTS_FW061_ALLOCATION_HPP

#include <cstddef>

namespace mikrobi::test {

// allocation.cpp replaces the global operator new of the test program. The ThreadSanitizer runtime
// of Clang on Linux defines that operator itself, so there nothing is counted or made to fail.
#if defined(__linux__) && defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define MIKROBI_TEST_REPLACES_NEW 0
#endif
#endif
#ifndef MIKROBI_TEST_REPLACES_NEW
#define MIKROBI_TEST_REPLACES_NEW 1
#endif
constexpr bool kReplacesNew = MIKROBI_TEST_REPLACES_NEW != 0;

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
