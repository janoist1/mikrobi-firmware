#include "mikrobi/wake/queue.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::wake {

void Queue::push(std::uint64_t first, const Block &pcm) noexcept {
    const auto next = pushed_.load(std::memory_order_relaxed);
    if (next - taken_.load(std::memory_order_acquire) == store_.size()) {
        dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        return;
    }
    store_[next % store_.size()] = {first, pcm};
    pushed_.store(next + 1, std::memory_order_release);
}

const Queue::Heard *Queue::front() const noexcept {
    const auto next = taken_.load(std::memory_order_relaxed);
    return next == pushed_.load(std::memory_order_acquire) ? nullptr
                                                           : &store_[next % store_.size()];
}

void Queue::pop() noexcept {
    MIKROBI_REQUIRE(front() != nullptr);
    taken_.store(taken_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

} // namespace mikrobi::wake
