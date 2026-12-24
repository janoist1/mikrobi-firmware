#include "mikrobi/cues/player.hpp"

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::cues {
using hal::Status;

void Player::start(Cue cue, hal::Generation generation) noexcept {
    MIKROBI_REQUIRE(!busy() && pool_.idle());
    tone_.emplace(cue);
    generation_ = generation;
    blocks_ = returned_ = filled_ = 0;
    samples_ = 0;
    over_ = false;
    refill();
}

void Player::finish() noexcept {
    over_ = true;
    pool_.seal();
}

void Player::refill() noexcept {
    while (!over_ && blocks_ - returned_ < slots) {
        const auto slot = static_cast<std::uint16_t>(first_.slot + blocks_ % slots);
        const hal::BufferHandle handle{first_.pool, slot};
        if (filled_ == 0) {
            filled_ = tone_->read(pool_.samples(handle).data(), block);
        }
        const auto count = filled_;
        if (count == 0) {
            finish();
            return;
        }
        const hal::AudioBlock audio{{handle, count * 2}, {samples_}, {count}, {Tone::rate}};
        const hal::Request request{{generation_, blocks_ + 1}, {{UINT64_MAX}}};
        const auto status = port_.play(request, audio, {this, complete});
        if (status == Status::busy) {
            return; // The port of the sim takes fewer blocks. This one goes first next time.
        }
        if (status != Status::ok) {
            finish();
            return;
        }
        filled_ = 0;
        ++blocks_;
        samples_ += count;
    }
}

void Player::complete(void *owner, const hal::PlayedAudio &event) noexcept {
    auto &player = *static_cast<Player *>(owner);
    ++player.returned_;
    player.over_ = player.over_ || event.transfer.result.status != Status::ok;
}

void Player::poll() noexcept {
    if (!busy()) {
        return;
    }
    refill();
    port_.poll();
    if (over_) {
        pool_.seal(); // Also after a failure, or the port never becomes idle.
        if (returned_ == blocks_ && pool_.idle()) {
            tone_.reset();
        }
    }
}

void Player::stop() noexcept {
    if (busy()) {
        over_ = true;
        port_.cancel(generation_);
        port_.poll(); // Both kinds of ports give everything back here.
        tone_.reset();
        MIKROBI_ENSURE(returned_ == blocks_);
    }
}

} // namespace mikrobi::cues
