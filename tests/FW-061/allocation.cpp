#include "allocation.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

namespace {

std::atomic<std::size_t> allocations{0};
std::atomic<int> successes_left{-1}; // Negative while no failure is armed.

#if MIKROBI_TEST_REPLACES_NEW
void *allocate(std::size_t size) noexcept {
    ++allocations;
    if (successes_left >= 0 && successes_left-- == 0) {
        return nullptr;
    }
    return std::malloc(size > 0 ? size : 1);
}
#endif

} // namespace

#if MIKROBI_TEST_REPLACES_NEW
void *operator new(std::size_t size) {
    auto *memory = allocate(size);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}
void *operator new(std::size_t size, const std::nothrow_t &) noexcept { return allocate(size); }
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete(void *memory, const std::nothrow_t &) noexcept { std::free(memory); }
#endif

namespace mikrobi::test {

std::size_t allocation_count() noexcept { return allocations; }
FailedAllocation::FailedAllocation(int successes) noexcept { successes_left = successes; }
FailedAllocation::~FailedAllocation() { successes_left = -1; }

} // namespace mikrobi::test
