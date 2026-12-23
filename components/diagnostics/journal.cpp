#include "mikrobi/diagnostics/journal.hpp"

#include <algorithm>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::diag {

namespace {

constexpr std::size_t index(Event event) noexcept { return static_cast<std::size_t>(event); }

} // namespace

std::optional<std::uint64_t> Turn::at_us(Event event) const noexcept {
    const auto stored = event == Event::vad_ended ? speech_end() : at_[index(event)];
    if (stored == 0 || (event == Event::vad_started && stored > speech_limit())) {
        return std::nullopt;
    }
    return stored - 1;
}

// After the endpoint or the first sound of the reply the VAD hears noise or the robot itself.
std::uint64_t Turn::speech_limit() const noexcept {
    const auto known = [](std::uint64_t time) { return time == 0 ? UINT64_MAX : time; };
    return std::min(known(endpoint_), known(at_[index(Event::tx_progress)]));
}

// The endpoint may arrive after marks that are later than it, so this decides when it is asked.
std::uint64_t Turn::speech_end() const noexcept {
    const auto limit = speech_limit();
    const auto kept = std::min<std::size_t>(voices_, voice_.size());
    Voice last;
    std::uint32_t starts = 0;
    std::uint32_t ends = 0;
    for (auto i = voices_ - kept; i < voices_; ++i) {
        const auto &voice = voice_[i % voice_.size()];
        if (voice.at > limit) {
            continue;
        }
        ++(voice.start ? starts : ends);
        if (voice.at >= last.at) {
            last = voice;
        }
    }
    // Without an endpoint a second segment can be the user after a pause or noise after the end.
    const bool unclear = endpoint_ == 0 && (starts > 1 || ends > 1 || voices_ > voice_.size());
    return last.start || unclear ? 0 : last.at;
}

// Writers on two cores overtake each other, so the times decide and not the order of arrival.
void Turn::mark(std::size_t event, std::uint64_t time) noexcept {
    MIKROBI_REQUIRE(event < event_count);
    const auto value = time + 1;
    const bool start = event == index(Event::vad_started);
    if ((start || event == index(Event::vad_ended)) && value <= speech_limit()) {
        voice_[voices_++ % voice_.size()] = {value, start};
    }
    auto &stored = at_[event];
    if (stored == 0 ||
        (event == index(Event::abort_last_old_pcm) ? value > stored : value < stored)) {
        stored = value;
    }
}

void Journal::poll(Recorder &recorder) noexcept {
    Entry entry;
    for (std::uint32_t i = 0; i < slot_count && recorder.take(entry); ++i) {
        apply(entry, recorder);
    }
    const auto lost = recorder.lost();
    for (std::size_t i = 0; i < size_; ++i) {
        turns_[i].incomplete |= turns_[i].lost_before_ != lost;
    }
}

void Journal::apply(const Entry &entry, const Recorder &recorder) noexcept {
    if (entry.kind == Entry::Kind::begin) {
        if (size_ == capacity) {
            ++turns_lost_;
            return;
        }
        auto &turn = turns_[size_++];
        turn = Turn{};
        turn.attempt = entry.attempt;
        turn.origin = static_cast<Origin>(entry.what);
        turn.lost_before_ = entry.value;
        for (std::size_t i = 0; i < count_count; ++i) {
            if (recorder.watched(static_cast<Count>(i))) {
                turn.counts[i] = 0;
            }
        }
        return;
    }
    auto *const end = turns_.data() + size_;
    auto *const turn = std::find_if(turns_.data(), end, [&entry](const Turn &candidate) {
        return candidate.attempt == entry.attempt;
    });
    if (turn == end) {
        ++unmatched_;
        return;
    }
    switch (entry.kind) {
    case Entry::Kind::begin:
        break;
    case Entry::Kind::mark:
        turn->mark(entry.what, entry.at_us);
        break;
    case Entry::Kind::queue_age: {
        // The oldest sample of the turn, with its own time.
        auto &at = turn->at_[index(Event::queue_sampled)];
        if (at == 0 || entry.value > turn->queue_age_us) {
            at = entry.at_us + 1;
            turn->queue_age_us = entry.value;
        }
        break;
    }
    case Entry::Kind::count: {
        const auto count = turn->counts[entry.what].value_or(0);
        turn->counts[entry.what] = count + std::min(entry.value, UINT32_MAX - count);
        break;
    }
    case Entry::Kind::finish:
        turn->outcome = static_cast<Outcome>(entry.what);
        break;
    case Entry::Kind::endpoint:
        if (turn->endpoint_ == 0 || entry.at_us + 1 < turn->endpoint_) {
            turn->endpoint_ = entry.at_us + 1;
        }
        break;
    }
}

void Journal::clear() noexcept {
    const bool open = size_ > 0 && !turns_[size_ - 1].outcome;
    if (open) {
        turns_[0] = turns_[size_ - 1];
    }
    size_ = open ? 1 : 0;
}

} // namespace mikrobi::diag
