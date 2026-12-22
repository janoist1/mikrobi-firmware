#include "allocation.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

namespace {

std::atomic<std::size_t> allocations{0};
std::atomic<int> successes_left{-1}; // Negative while no failure is armed.

bool refuse() noexcept {
    ++allocations;
    return successes_left >= 0 && successes_left-- == 0;
}

} // namespace

#ifdef MIKROBI_TEST_WRAPS_NEW
// Clang's ThreadSanitizer runtime on Linux defines operator new itself. There the linker sends the
// calls of the program here (--wrap) and the runtime still sees each allocation.
void *real_new(std::size_t size) __asm__("__real__Znwm");
void *real_new(std::size_t size, const std::nothrow_t &tag) noexcept
    __asm__("__real__ZnwmRKSt9nothrow_t");
void *counted_new(std::size_t size) __asm__("__wrap__Znwm");
void *counted_new(std::size_t size, const std::nothrow_t &tag) noexcept
    __asm__("__wrap__ZnwmRKSt9nothrow_t");

void *counted_new(std::size_t size) {
    if (refuse()) {
        throw std::bad_alloc();
    }
    return real_new(size);
}
void *counted_new(std::size_t size, const std::nothrow_t &tag) noexcept {
    return refuse() ? nullptr : real_new(size, tag);
}
#else
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
    return refuse() ? nullptr : std::malloc(size > 0 ? size : 1);
}
void *operator new(std::size_t size) {
    auto *memory = operator new(size, std::nothrow);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete(void *memory, const std::nothrow_t &) noexcept { std::free(memory); }
#endif

namespace mikrobi::test {

std::size_t allocation_count() noexcept { return allocations; }
FailedAllocation::FailedAllocation(int successes) noexcept { successes_left = successes; }
FailedAllocation::~FailedAllocation() { successes_left = -1; }

} // namespace mikrobi::test
