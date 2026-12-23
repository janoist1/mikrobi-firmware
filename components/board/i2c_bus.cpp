#include "mikrobi/board/i2c_bus.hpp"

namespace mikrobi::board {
using hal::Status;

Status I2cBus::transfer(std::uint8_t address, const std::uint8_t *out, std::size_t out_bytes,
                        std::uint8_t *in, std::size_t in_bytes, std::uint32_t timeout_us) noexcept {
    // The addresses outside this range are reserved.
    if (address < 0x08 || address > 0x77 || out_bytes + in_bytes == 0 ||
        (out_bytes != 0 && out == nullptr) || (in_bytes != 0 && in == nullptr)) {
        return Status::invalid;
    }
    const auto start = driver_.now().us;
    if (!driver_.lock_i2c(timeout_us)) {
        return Status::timed_out;
    }
    const auto waited = driver_.now().us - start;
    auto status = Status::timed_out;
    if (waited < timeout_us) {
        const auto left = static_cast<std::uint32_t>(timeout_us - waited);
        status = driver_.transfer_i2c(address, out, out_bytes, in, in_bytes, left);
        // The SDK does not tell a timeout from a missing answer, the clock does.
        if (status == Status::io_error && driver_.now().us - start >= timeout_us) {
            status = Status::timed_out;
        }
    }
    driver_.unlock_i2c();
    return status;
}

} // namespace mikrobi::board
