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
    // In any order, each at most once and nothing else. A number is an uint32 in digits.
    bool members() noexcept {
        if (!take("{")) {
            return false;
        }
        do {
            const bool good = take("\"level\"")      ? number(level)
                              : take("\"value\"")    ? number(value)
                              : take("\"revision\"") ? number(revision)
                              : take("\"name\"")     ? word()
                                                 : take("\"factory\"") && !factory && take(":") &&
                                                       (factory = take("true"));
            if (!good) {
                return false;
            }
        } while (take(","));
        return take("}") && left_.empty();
    }
    using Number = std::optional<std::uint32_t>;
    Number level, value, revision;
    std::optional<wire::Text> name;
    bool factory = false;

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
    bool number(Number &into) noexcept {
        if (into || !take(":")) {
            return false;
        }
        std::uint64_t found = 0;
        std::size_t digits = 0;
        for (; digits < left_.size() && left_[digits] >= '0' && left_[digits] <= '9'; ++digits) {
            found = found * 10 + static_cast<unsigned>(left_[digits] - '0');
            if (found > UINT32_MAX) {
                return false;
            }
        }
        left_.remove_prefix(digits);
        skip();
        into = static_cast<std::uint32_t>(found);
        return digits != 0;
    }
    bool word() noexcept {
        if (name || !take(":") || left_.empty() || left_.front() != '"') {
            return false;
        }
        left_.remove_prefix(1);
        const auto size = left_.find('"');
        if (size == wire::Text::npos) {
            return false;
        }
        name = left_.substr(0, size);
        left_.remove_prefix(size + 1);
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
    Writer &operator<<(std::uint32_t number) noexcept {
        std::uint32_t unit = 1;
        while (number / unit >= 10) {
            unit *= 10;
        }
        for (; unit > 0; unit /= 10) {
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

bool Registry::Order::operator==(const Order &other) const noexcept {
    return what == other.what && knob == other.knob && value == other.value &&
           revision == other.revision;
}

void Registry::call(const wire::Call &asked, std::uint64_t received_us,
                    std::uint64_t now_us) noexcept {
    poll(now_us);
    // The running job needs a place for its own result.
    if (count_ + (running_ != nullptr ? 1U : 0U) >= waiting) {
        return;
    }
    if (asked.name == "volume" || asked.name == "audio.set") {
        change(asked, received_us, now_us);
    } else if (asked.name != "status" && asked.name != "audio.get") {
        answer(asked.id, "denied"); // The contract knows it, and this build cannot do it.
    } else if (!Args(asked.args.json).none()) {
        answer(asked.id, "invalid");
    } else {
        read(asked);
    }
}

void Registry::read(const wire::Call &asked) noexcept {
    auto &reply = answer(asked.id, "ok");
    Writer out(reply.data.data(), reply.size);
    if (asked.name == "status") {
        const auto state = device_.state();
        out << R"({"level":)" << state.volume;
        if (state.battery) {
            out << R"(,"battery":)" << *state.battery << R"(,"charging":)"
                << wire::Text(state.charging ? "true" : "false");
        }
        out << "}";
        return;
    }
    const auto &tuning = device_.tuning();
    out << R"({"revision":)" << tuning.revision() << R"(,"values":[)";
    wire::Text comma = "";
    for (std::size_t i = 0; i < knobs; ++i) {
        const auto knob = static_cast<Knob>(i);
        if (const auto limits = tuning.limits(knob)) {
            out << comma << R"({"name":")" << limits->name << R"(","unit":")" << limits->unit
                << R"(","value":)" << tuning.applied(knob) << R"(,"wanted":)" << tuning.wanted(knob)
                << R"(,"default":)" << tuning.factory(knob) << R"(,"min":)" << limits->low
                << R"(,"max":)" << limits->high << R"(,"step":)" << limits->step << "}";
            comma = ",";
        }
    }
    out << "]}";
}

// None for arguments that no state of this robot allows.
std::optional<Registry::Order> Registry::order(const wire::Call &asked) noexcept {
    Args args(asked.args.json);
    if (!args.members()) {
        return std::nullopt;
    }
    Order order;
    if (asked.name == "volume") {
        order.value = static_cast<std::uint16_t>(args.level.value_or(0));
        const bool good = args.level && *args.level <= 100 && !args.value && !args.revision &&
                          !args.name && !args.factory;
        return good ? std::optional(order) : std::nullopt;
    }
    if (!args.revision || args.level) {
        return std::nullopt;
    }
    order.revision = *args.revision;
    if (args.factory) {
        order.what = Order::What::factory;
        return args.name || args.value ? std::nullopt : std::optional(order);
    }
    const auto knob = args.name ? device_.tuning().find(*args.name) : std::nullopt;
    if (!knob || !args.value || !device_.tuning().allows(*knob, *args.value)) {
        return std::nullopt;
    }
    order.what = Order::What::tune;
    order.knob = *knob;
    order.value = static_cast<std::uint16_t>(*args.value);
    return order;
}

void Registry::change(const wire::Call &asked, std::uint64_t received_us,
                      std::uint64_t now_us) noexcept {
    const auto wanted = order(asked);
    const auto *known = find(asked.id);
    if (!wanted || (known && !(known->order == *wanted && known->ttl_ms == asked.ttl_ms))) {
        answer(asked.id, "invalid");
        return;
    }
    if (known) {
        asked_ = asked_ || known == running_;
        answer(*known);
        return;
    }
    if (wanted->what != Order::What::volume && wanted->revision != device_.tuning().revision()) {
        answer(asked.id, "invalid"); // Its sender has seen other values.
        return;
    }
    auto *entry = running_ != nullptr ? nullptr : vacant(now_us);
    if (entry == nullptr) {
        answer(asked.id, "busy");
        return;
    }
    *entry = {};
    entry->id = asked.id;
    entry->order = *wanted;
    entry->ttl_ms = asked.ttl_ms;
    running_ = entry;
    asked_ = true;
    deadline_us_ = received_us + std::uint64_t{asked.ttl_ms} * 1000;
    if (now_us >= deadline_us_) {
        settle(Outcome::failed, now_us); // It was too late to begin.
        return;
    }
    begin(*wanted);
    poll(now_us);
}

void Registry::begin(const Order &wanted) noexcept {
    switch (wanted.what) {
    case Order::What::volume:
        job_ = job_ % 0xffffffU + 1; // Never zero, and it leaves a device eight bits beside it.
        device_.set_volume(static_cast<std::uint8_t>(wanted.value), job_);
        break;
    case Order::What::tune:
        device_.tuning().want(wanted.knob, wanted.value);
        break;
    case Order::What::factory:
        device_.tuning().want_factory();
        break;
    }
}

// Whether the running job is done, with what it has led to.
bool Registry::over() noexcept {
    auto &job = *running_;
    if (job.order.what == Order::What::volume) {
        job.applied = device_.state().volume;
        return device_.done() == job_;
    }
    const auto &tuning = device_.tuning();
    const bool one = job.order.what == Order::What::tune;
    job.waits = !(one ? tuning.settled(job.order.knob) : tuning.settled());
    job.applied = tuning.applied(job.order.knob);
    job.revision = tuning.revision();
    return !job.waits || (device_.talking() && !(one && is_look(job.order.knob)));
}

void Registry::poll(std::uint64_t now_us) noexcept {
    if (running_ == nullptr) {
        return;
    }
    if (now_us >= deadline_us_) {
        settle(Outcome::unknown, now_us);
    } else if (over()) {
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
        Writer out(reply.data.data(), reply.size);
        if (entry.order.what == Order::What::volume) {
            out << R"({"level":)" << entry.applied << "}";
            break;
        }
        out << R"({"revision":)" << entry.revision << R"(,"waits":)"
            << wire::Text(entry.waits ? "true" : "false");
        if (entry.order.what == Order::What::tune) {
            out << R"(,"value":)" << entry.applied;
        }
        out << "}";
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
