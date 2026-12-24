#ifndef MIKROBI_TESTS_FW011_FAKES_HPP
#define MIKROBI_TESTS_FW011_FAKES_HPP

#include "mikrobi/audio/driver/duplex.hpp"
#include "mikrobi/board/t25s.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace mikrobi::test {
using namespace audio::driver;
using hal::Status;

// The board, reduced to time and the I2C bus with one codec.
class Chip final : public board::Driver {
  public:
    std::uint64_t time = 1'000;
    std::vector<std::string> *log{};
    std::vector<std::pair<int, int>> writes; // Tried ones, also those that failed.
    std::vector<std::uint64_t> ended;        // When each of them ended.
    std::map<int, int> registers;
    Status absent = Status::io_error; // What a missing answer looks like.
    std::uint64_t answers_at{};       // The codec is dead before this time.
    int fail_write = -1;              // This write, counted from 0, and all later ones.
    int probes{};
    std::uint32_t cost = 300; // Time of a transfer with an answer.
    int address{};
    bool write_only{}; // It answers a read, but never with what was written.

    // The chip loses everything and answers on, with the power registers of the datasheet.
    void reset() { registers = {{0x02, 0xc3}, {0x03, 0xfc}, {0x04, 0xc0}, {0x19, 0x32}}; }

    Status transfer_i2c(std::uint8_t to, const std::uint8_t *out, std::size_t out_bytes,
                        std::uint8_t *in, std::size_t in_bytes,
                        std::uint32_t timeout_us) noexcept override {
        address = to;
        const bool dead = time < answers_at;
        time += dead && absent == Status::timed_out ? timeout_us : cost;
        if (in_bytes != 0) {
            ++probes;
            const auto kept = registers.find(out[0]);
            in[0] = write_only || kept == registers.end() ? 0xff
                                                          : static_cast<std::uint8_t>(kept->second);
            return dead ? absent : Status::ok;
        }
        if (out_bytes != 2) {
            return Status::invalid;
        }
        const auto index = static_cast<int>(writes.size());
        writes.emplace_back(out[0], out[1]);
        ended.push_back(time);
        if (dead || (fail_write >= 0 && index >= fail_write)) {
            return absent;
        }
        registers[out[0]] = out[1];
        if (log != nullptr && (out[0] == 0x19 || out[0] == 0x04)) {
            log->push_back(out[0] == 0x04   ? out[1] == 0x3c ? "codec on" : "codec off"
                           : out[1] == 0x32 ? "unmute"
                                            : "mute");
        }
        return Status::ok;
    }
    bool lock_i2c(std::uint32_t) noexcept override { return true; }
    void unlock_i2c() noexcept override {}
    hal::MonotonicTime now() noexcept override { return {time}; }
    void wait_us(std::uint32_t us) noexcept override { time += us; }

    Status set_rail(bool) noexcept override { return Status::ok; }
    Status set_backlight(std::uint8_t) noexcept override { return Status::ok; }
    Status open(board::Part) noexcept override { return Status::ok; }
    void close(board::Part) noexcept override {}
    bool button_down() noexcept override { return false; }
    Status command(std::uint8_t, const std::uint8_t *, std::size_t) noexcept override {
        return Status::ok;
    }
    Status send(std::uint8_t, const std::uint8_t *, std::size_t) noexcept override {
        return Status::ok;
    }
    bool sending() noexcept override { return false; }
};

// The sample that the microphone gives at a frame since the start of the DMA.
constexpr std::int16_t voice(std::uint64_t frame) {
    return static_cast<std::int16_t>(frame % 30'011 + 1);
}

// Two rings of DMA buffers that move with the time. The DMA fixes what it sends when it begins
// with a buffer, and it writes a received buffer during the whole block.
class FakeI2s final : public I2s {
  public:
    explicit FakeI2s(Chip &chip) : chip_(chip) {}

    std::vector<std::string> log;
    Status open_result = Status::ok;
    Status start_result = Status::ok;
    bool rx_dead{};
    bool tx_dead{};
    unsigned hidden{};               // So many blocks finish without a notice, in both directions.
    unsigned shorted{};              // So many notices have half the size.
    unsigned broken{};               // So many notices have no buffer.
    unsigned repeated{};             // So many notices come twice, 5 us apart.
    std::uint32_t delay{};           // The notices carry a time that is late by this.
    std::uint32_t read_cost{};       // Time that passes at each look at the clock.
    std::vector<std::int16_t> heard; // All frames sent, left slot.
    bool slots_differ{};
    std::uint64_t blocks{};

    Status open(Notices &received, Notices &sent) noexcept override {
        log.push_back("open");
        received_ = &received;
        sent_ = &sent;
        rx_ = {};
        tx_ = {};
        return open_result;
    }
    void close() noexcept override { log.push_back("close"); }
    Status start() noexcept override {
        log.push_back("start");
        if (start_result == Status::ok) {
            next_ = chip_.time + block_us;
            blocks = 0;
            heard.clear();
            running_ = true;
            begin();
        }
        return start_result;
    }
    void stop() noexcept override {
        log.push_back("stop");
        running_ = false;
    }
    void wait(std::uint32_t limit_us) noexcept override {
        const auto until = chip_.time + limit_us;
        run_to(running_ ? std::min(until, std::max(next_, chip_.time)) : until);
    }
    hal::MonotonicTime now() const noexcept override {
        if (read_cost != 0) {
            const_cast<FakeI2s *>(this)->run_to(chip_.time + read_cost);
        }
        return {chip_.time};
    }

    void run_to(std::uint64_t time) noexcept {
        while (running_ && next_ <= time) {
            finish();
            next_ += block_us;
        }
        chip_.time = std::max(chip_.time, time);
    }
    void run_blocks(unsigned count) noexcept { run_to(next_ + (count - 1) * block_us); }

  private:
    using Buffer = std::array<std::int16_t, block_samples>;

    void finish() noexcept {
        const auto slot = blocks % ring_blocks;
        const auto first = blocks * block_frames;
        for (unsigned i = 0; i < block_frames && !rx_dead; ++i) {
            rx_[slot][2 * i] = voice(first + i);
            rx_[slot][2 * i + 1] = 32'767; // As on this board.
        }
        Notice notice{nullptr, shorted != 0 ? block_bytes / 2 : block_bytes, {next_ + delay}};
        if (hidden != 0) {
            --hidden;
        } else {
            if (!rx_dead) {
                notice.buffer = broken != 0 ? nullptr : rx_[slot].data();
                push(*received_, notice);
            }
            if (!tx_dead) {
                notice.buffer = broken != 0 ? nullptr : tx_[slot].data();
                push(*sent_, notice);
                tx_[slot].fill(0);
            }
            shorted -= shorted != 0 ? 1 : 0;
            broken -= broken != 0 ? 1 : 0;
            repeated -= repeated != 0 ? 1 : 0;
        }
        ++blocks;
        begin();
    }
    void push(Notices &notices, Notice notice) const noexcept {
        notices.push(notice);
        if (repeated != 0) {
            notice.at.us += 5;
            notices.push(notice);
        }
    }
    void begin() noexcept {
        const auto &buffer = tx_[blocks % ring_blocks];
        for (unsigned i = 0; i < block_frames && !tx_dead; ++i) {
            heard.push_back(buffer[2 * i]);
            slots_differ = slots_differ || buffer[2 * i] != buffer[2 * i + 1];
        }
    }

    Chip &chip_;
    Notices *received_{};
    Notices *sent_{};
    std::array<Buffer, ring_blocks> rx_{};
    std::array<Buffer, ring_blocks> tx_{};
    std::uint64_t next_{};
    bool running_{};
};

// Everything together, as the audio task sees it.
struct Rig {
    Chip chip;
    board::I2cBus bus{chip};
    Es8388 codec{bus, board::t25s::audio::i2c_address};
    FakeI2s i2s{chip};
    Duplex duplex{i2s, codec, 0};
    // Position 0 of the driver is this frame of the DMA: one round to learn, and one block.
    static constexpr std::uint64_t origin = (ring_blocks + 1) * block_frames;

    Rig() { chip.log = &i2s.log; }
    bool start() { return duplex.start().ok(); }
    std::vector<std::int16_t> heard() const {
        return {i2s.heard.begin() + origin, i2s.heard.end()};
    }
};

inline Block tone(std::int16_t first) {
    Block block{};
    std::iota(block.begin(), block.end(), first);
    return block;
}

inline bool silent(const std::vector<std::int16_t> &samples, std::size_t from, std::size_t to) {
    return to <= samples.size() && std::all_of(samples.begin() + static_cast<std::ptrdiff_t>(from),
                                               samples.begin() + static_cast<std::ptrdiff_t>(to),
                                               [](std::int16_t sample) { return sample == 0; });
}

} // namespace mikrobi::test

#endif
