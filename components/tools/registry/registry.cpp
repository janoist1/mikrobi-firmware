#include "mikrobi/tools/registry.hpp"

#include <algorithm>

namespace mikrobi::tools {
namespace {

// The members that the base methods have, from a text that the wire codec has checked. An unusual
// spelling, such as an escaped name, is refused.
class Args {
  public:
    explicit Args(wire::Text json) noexcept : left_(json) {}

    bool none() noexcept { return take("{") && take("}") && left_.empty(); }
    std::optional<std::uint8_t> level() noexcept {
        if (!take("{") || !take("\"level\"") || !take(":")) {
            return std::nullopt;
        }
        unsigned value = 0;
        std::size_t digits = 0;
        for (; digits < left_.size() && left_[digits] >= '0' && left_[digits] <= '9'; ++digits) {
            value = std::min(value * 10 + static_cast<unsigned>(left_[digits] - '0'), 101U);
        }
        left_.remove_prefix(digits);
        if (digits == 0 || value > 100 || !take("}") || !left_.empty()) {
            return std::nullopt;
        }
        return static_cast<std::uint8_t>(value);
    }

  private:
    void skip() noexcept {
        left_.remove_prefix(std::min(left_.find_first_not_of(" \t\r\n"), left_.size()));
    }
    bool take(wire::Text part) noexcept {
        skip();
        if (left_.substr(0, part.size()) != part) {
            return false;
        }
        left_.remove_prefix(part.size());
        skip();
        return true;
    }
    wire::Text left_;
};

// Into a buffer that every caller sizes for its longest text.
class Writer {
  public:
    Writer(char *out, std::size_t &size) noexcept : out_(out), size_(size) {}
    Writer &operator<<(wire::Text text) noexcept {
        std::copy(text.begin(), text.end(), out_ + size_);
        size_ += text.size();
        return *this;
    }
    Writer &operator<<(std::uint8_t number) noexcept {
        for (unsigned unit = number < 10 ? 1 : number < 100 ? 10 : 100; unit > 0; unit /= 10) {
            out_[size_++] = static_cast<char>('0' + number / unit % 10);
        }
        return *this;
    }

  private:
    char *out_;
    std::size_t &size_;
};

} // namespace

void Registry::Id::operator=(wire::Text from) noexcept {
    size = static_cast<std::uint8_t>(std::min(from.size(), text.size()));
    std::copy_n(from.begin(), size, text.begin());
}

void Registry::call(const wire::Call &asked, std::uint64_t received_us,
                    std::uint64_t now_us) noexcept {
    poll(now_us);
    // The running job needs a place for its own result.
    if (count_ + (running_ != nullptr ? 1U : 0U) >= waiting) {
        return;
    }
    if (asked.name == "volume") {
        volume(asked, received_us, now_us);
    } else if (asked.name != "status") {
        answer(asked.id, "denied"); // The contract knows it, and this build cannot do it.
    } else if (!Args(asked.args.json).none()) {
        answer(asked.id, "invalid");
    } else {
        const auto state = device_.state();
        auto &reply = answer(asked.id, "ok");
        Writer out(reply.data.data(), reply.size);
        out << R"({"level":)" << state.volume;
        if (state.battery) {
            out << R"(,"battery":)" << *state.battery << R"(,"charging":)"
                << wire::Text(state.charging ? "true" : "false");
        }
        out << "}";
    }
}

void Registry::volume(const wire::Call &asked, std::uint64_t received_us,
                      std::uint64_t now_us) noexcept {
    const auto level = Args(asked.args.json).level();
    const auto *known = find(asked.id);
    if (!level || (known && (known->level != *level || known->ttl_ms != asked.ttl_ms))) {
        answer(asked.id, "invalid");
        return;
    }
    if (known) {
        asked_ = asked_ || known == running_;
        answer(*known);
        return;
    }
    auto *entry = running_ != nullptr ? nullptr : vacant(now_us);
    if (entry == nullptr) {
        answer(asked.id, "busy");
        return;
    }
    *entry = {};
    entry->id = asked.id;
    entry->level = *level;
    entry->ttl_ms = asked.ttl_ms;
    running_ = entry;
    asked_ = true;
    deadline_us_ = received_us + std::uint64_t{asked.ttl_ms} * 1000;
    if (now_us >= deadline_us_) {
        settle(Outcome::failed, now_us); // It was too late to begin.
        return;
    }
    job_ = job_ % 0xffffffU + 1; // Never zero, and it leaves a device eight bits beside it.
    device_.set_volume(*level, job_);
    poll(now_us);
}

void Registry::poll(std::uint64_t now_us) noexcept {
    if (running_ == nullptr) {
        return;
    }
    if (now_us >= deadline_us_) {
        settle(Outcome::unknown, now_us);
    } else if (device_.done() == job_) {
        running_->applied = device_.state().volume;
        settle(Outcome::ok, now_us);
    }
}

void Registry::settle(Outcome outcome, std::uint64_t now_us) noexcept {
    running_->outcome = outcome;
    running_->settled_us = now_us;
    if (asked_) {
        answer(*running_);
    }
    running_ = nullptr;
    asked_ = false;
}

void Registry::close() noexcept {
    first_ = count_ = 0;
    asked_ = false;
}

template <typename Wanted> Registry::Entry *Registry::first(Wanted wanted) noexcept {
    auto *const end = ledger_.data() + ledger_.size();
    auto *const found = std::find_if(ledger_.data(), end, wanted);
    return found == end ? nullptr : found;
}

Registry::Entry *Registry::find(wire::Text id) noexcept {
    return first([id](const Entry &entry) { return entry.id.view() == id; });
}

Registry::Entry *Registry::vacant(std::uint64_t now_us) noexcept {
    return first([now_us](const Entry &entry) {
        return entry.id.size == 0 || now_us - entry.settled_us >= retention_us;
    });
}

void Registry::answer(const Entry &entry) noexcept {
    switch (entry.outcome) {
    case Outcome::running:
        answer(entry.id.view(), "pending");
        break;
    case Outcome::ok: {
        auto &reply = answer(entry.id.view(), "ok");
        Writer(reply.data.data(), reply.size) << R"({"level":)" << entry.applied << "}";
        break;
    }
    case Outcome::failed:
        answer(entry.id.view(), "failed");
        break;
    case Outcome::unknown:
        answer(entry.id.view(), "unknown");
        break;
    }
}

// Pre: there is a place, see `call`.
Registry::Reply &Registry::answer(wire::Text id, wire::Text status) noexcept {
    auto &reply = replies_[(first_ + count_++) % waiting];
    reply.id = id;
    reply.status = status;
    reply.size = 0;
    return reply;
}

const wire::Result *Registry::front() noexcept {
    if (count_ == 0) {
        return nullptr;
    }
    const auto &reply = replies_[first_];
    result_ = {reply.id.view(), reply.status, std::nullopt};
    if (reply.size != 0) {
        result_.data = wire::Object{{reply.data.data(), reply.size}};
    }
    return &result_;
}

void Registry::pop() noexcept {
    if (count_ != 0) {
        first_ = (first_ + 1) % waiting;
        --count_;
    }
}

} // namespace mikrobi::tools
