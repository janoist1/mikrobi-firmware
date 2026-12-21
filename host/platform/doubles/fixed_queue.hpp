#ifndef MIKROBI_HOST_PLATFORM_DOUBLES_FIXED_QUEUE_HPP
#define MIKROBI_HOST_PLATFORM_DOUBLES_FIXED_QUEUE_HPP

#include <array>
#include <cstddef>

namespace mikrobi::host {

// Values in arrival order without allocation. A full queue refuses the next one.
template <typename Value, std::size_t capacity> class FixedQueue {
  public:
    [[nodiscard]] bool push(const Value &value) noexcept {
        if (size_ == capacity) {
            return false;
        }
        values_[(first_ + size_) % capacity] = value;
        ++size_;
        return true;
    }
    bool empty() const noexcept { return size_ == 0; }
    // Only for a queue that is not empty.
    const Value &front() const noexcept { return values_[first_]; }
    void pop() noexcept {
        if (size_ > 0) {
            first_ = (first_ + 1) % capacity;
            --size_;
        }
    }
    void clear() noexcept { size_ = 0; }

  private:
    std::array<Value, capacity> values_{};
    std::size_t first_ = 0;
    std::size_t size_ = 0;
};

} // namespace mikrobi::host

#endif
