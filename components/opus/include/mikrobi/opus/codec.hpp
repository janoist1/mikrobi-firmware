#ifndef MIKROBI_OPUS_CODEC_HPP
#define MIKROBI_OPUS_CODEC_HPP

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/audio_playback.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace mikrobi::opus {

enum class Direction { up, down };
enum class Application { audio, voip };

struct Profile {
    unsigned up_ms = 20;
    unsigned down_ms = 20;
    unsigned cap = 512;
    Application application = Application::audio;
    int bitrate = 24000;
    int complexity = 4;
};

using Capture = std::array<std::int16_t, 960>;
struct Packet {
    std::array<std::uint8_t, 1275> data{};
    unsigned bytes{};
};

// Caller supplies a distinct output slot. Only the selected direction and valid prefix
// are published on success. Check generation again before forwarding delayed output.
struct Output {
    Direction direction{};
    hal::Generation generation{};
    hal::SamplePosition first{};
    hal::SampleDuration valid{};
    bool padded{};
    Packet packet{};
    std::array<std::int16_t, 1440> pcm{};

    hal::AudioBlock playback(hal::BufferHandle slot) const noexcept {
        MIKROBI_REQUIRE(direction == Direction::down && valid.value > 0 &&
                        valid.value <= pcm.size());
        return {{slot, static_cast<std::uint32_t>(valid.value * 2)}, first, valid, {24000}};
    }
};

// Nonblocking, per-worker measurements. CPU is cumulative scheduled time,
// independent of the monotonic queue clock. Stack is peak bytes used.
struct Usage {
    std::uint64_t cpu_us{};
    std::uint32_t stack_bytes{};
};

class Meter {
  public:
    virtual ~Meter() = default;
    virtual Usage read() const noexcept = 0;
};

struct Counters {
    std::uint64_t packets{}, full{}, errors{}, cpu_us{}, max_cpu_us{}, max_age_us{};
    std::uint32_t peak_stack_bytes{}, peak_packet_bytes{};
    std::size_t peak_depth{};
    std::uint64_t longest_burst{}; // Consecutive packets served without idle or switching.
};

class Storage {
    friend class Codec;
    struct Frame {
        hal::MonotonicTime queued{};
        hal::SamplePosition first{};
        hal::SampleDuration valid{};
    };
    struct Upload : Frame {
        Capture pcm{};
    };
    struct Download : Frame {
        Packet packet{};
    };

    // The pinned mono states require 15268 and 18404 bytes on arm64. Check before init.
    alignas(std::max_align_t) unsigned char encoder_[16384]{};
    alignas(std::max_align_t) unsigned char decoder_[20480]{};
    std::array<Upload, 4> up_{};
    std::array<Download, 12> down_{};
    bool claimed_{};

  public:
    Storage() = default;
    Storage(const Storage &) = delete;
    Storage &operator=(const Storage &) = delete;
};

// One serialized worker per robot. Exclusive storage, clock and meter outlive the owner.
// No external loans survive a call. No callbacks or heap. The session owns wire IDs,
// continuity, shared queue budgets and half-duplex admission. Generations are local,
// strictly increasing per direction across reconnects. Never wrap or reuse them.
class Codec {
  public:
    Codec(Storage &storage, const hal::MonotonicClock &clock, const Meter &meter,
          const Profile &profile = {}) noexcept;
    ~Codec();
    Codec(const Codec &) = delete;
    Codec &operator=(const Codec &) = delete;

    // Success replaces this lane, drops pending work and starts fresh codec history.
    // Cancel fences through the supplied generation even before open. Both are synchronous.
    hal::Status open(Direction direction, hal::Generation generation) noexcept;
    void cancel(Direction direction, hal::Generation through) noexcept;
    std::size_t depth(Direction direction) const noexcept;
    const Counters &counters(Direction direction) const noexcept;

    // Copy mono 16 kHz PCM at the block's stream position. A short block seals upload.
    // Busy retains nothing. Caller handles backpressure. Queue limits are 80 ms hot PCM
    // and 240 ms compressed. The caller budgets downstream queues separately.
    hal::Status upload(hal::Generation generation, const hal::AudioBlock &block,
                       const Capture &pcm) noexcept;
    // Submit validated, ordered wire payloads. Padded tail waits for media_end's
    // exclusive count. Corrupt media purges and fences download before returning.
    hal::Status download(hal::Generation generation, const Packet &packet, bool padded) noexcept;
    hal::Status finish(hal::Generation generation, hal::SamplePosition end) noexcept;

    // At most one packet per call. Below 40 ms of playable 24 kHz samples, prefer
    // ready download. Otherwise prefer upload. Unavailable means no eligible packet.
    // All non-successes invalidate output. Codec failure retires the affected lane.
    hal::Status step(hal::SampleDuration playable, Output &out) noexcept;

  private:
    struct Lane {
        hal::Generation generation{};
        bool active{}, sealed{};
        std::size_t head{}, count{};
        std::uint64_t burst{};
        Counters stats{};
        bool accepts(hal::Generation id) const noexcept {
            return active && id.value == generation.value;
        }
    };
    Storage &storage_;
    const hal::MonotonicClock &clock_;
    const Meter &meter_;
    const Profile profile_;
    Lane up_{}, down_{};
    hal::SamplePosition received_{};
    bool waiting_{};

    Lane &lane(Direction direction) noexcept;
    hal::Status fail(Direction direction) noexcept;
    bool initialize(Direction direction) noexcept;
    bool encode(Output &out) noexcept;
    bool decode(Output &out) noexcept;
    void record(Lane &current, Usage before, std::uint64_t age, unsigned bytes) noexcept;
    void check() const noexcept {
        MIKROBI_INVARIANT(storage_.claimed_);
        MIKROBI_INVARIANT(up_.count <= storage_.up_.size() && up_.count * profile_.up_ms <= 80);
        MIKROBI_INVARIANT(down_.count <= storage_.down_.size() &&
                          down_.count * profile_.down_ms <= 240);
        MIKROBI_INVARIANT(up_.active || up_.count == 0);
        MIKROBI_INVARIANT(down_.active || down_.count == 0);
        MIKROBI_INVARIANT(!waiting_ || (down_.sealed && down_.count != 0));
    }
};

} // namespace mikrobi::opus
#endif
