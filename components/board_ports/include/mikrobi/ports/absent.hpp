#ifndef MIKROBI_PORTS_ABSENT_HPP
#define MIKROBI_PORTS_ABSENT_HPP

#include "mikrobi/hal/absent.hpp"
#include "mikrobi/hal/storage.hpp"
#include "mikrobi/hal/wake_inference.hpp"

namespace mikrobi::ports {

// This build has no wake detector. Every block is refused, so nobody can take the silence of this
// port for a detector that listens. The button is the only way to start a turn.
class AbsentWake final : public hal::WakeInference {
  public:
    hal::Status infer(hal::Request, hal::Buffer, hal::SamplePosition, hal::SampleRate,
                      hal::Receiver<hal::WakeResult>) noexcept override {
        return hal::Status::unavailable;
    }
    void poll() noexcept override {}
    void cancel(hal::Generation) noexcept override {}
};

// The robot keeps no record of its own yet, and nothing may write to the flash of the old firmware.
// The saved Wi-Fi networks come through migrate::TextSource, which has no way to write.
class AbsentStorage final : public hal::Storage {
  public:
    hal::Status read_record(hal::Request, hal::RecordKey, hal::Buffer,
                            hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unavailable;
    }
    hal::Status write_record(hal::Request, hal::RecordKey, hal::Buffer,
                             hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unavailable;
    }
    hal::Status read_flash(hal::Request, std::uint32_t, hal::Buffer,
                           hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unavailable;
    }
    hal::Status program_flash(hal::Request, std::uint32_t, hal::Buffer,
                              hal::Receiver<hal::BufferCompletion>) noexcept override {
        return hal::Status::unavailable;
    }
    hal::Status erase_flash(hal::Request, hal::FlashRange,
                            hal::Receiver<hal::Completion>) noexcept override {
        return hal::Status::unavailable;
    }
    void poll() noexcept override {}
    void cancel(hal::Generation) noexcept override {}
};

} // namespace mikrobi::ports

#endif
