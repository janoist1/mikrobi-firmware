#include "scripted_ble.hpp"

#include <algorithm>
#include <random>

namespace mikrobi::host {

using hal::Status;

namespace {

bool same(const hal::BleCharacteristic &left, const hal::BleCharacteristic &right) noexcept {
    return left.service == right.service && left.characteristic == right.characteristic;
}

bool same(const hal::BlePeer &left, const hal::BlePeer &right) noexcept {
    return left.address == right.address && left.random_address == right.random_address;
}

constexpr auto kAll = [](const auto &) { return true; };

} // namespace

std::optional<BleLoss> BleLoss::seeded(std::uint32_t seed, std::size_t exchanges) {
    if (exchanges == 0) {
        return std::nullopt;
    }
    std::mt19937 random(seed);
    const auto exchange = random() % exchanges;
    return BleLoss{exchange,
                   random() % 2 == 0 ? Checkpoint::before_effect : Checkpoint::after_effect};
}

template <std::size_t capacity>
bool ScriptedBle::Data<capacity>::assign(const std::uint8_t *data, std::size_t count) noexcept {
    if (count > capacity) {
        return false;
    }
    std::copy_n(data, count, bytes.begin());
    size = count;
    return true;
}

Status ScriptedBle::copy_out(const Value &value, hal::Buffer buffer, std::uint8_t *output,
                             hal::BufferCompletion &event) noexcept {
    if (value.size > buffer.bytes) {
        return Status::no_space;
    }
    std::copy_n(value.bytes.begin(), value.size, output);
    event.bytes = static_cast<std::uint32_t>(value.size);
    return Status::ok;
}

ScriptedBle::ScriptedBle(BufferPool &pool, const hal::MonotonicClock &clock, hal::BlePeer peer,
                         std::uint16_t att_mtu)
    : clock_(clock), peer_(peer),
      transfer_limit_(std::min(value_capacity, std::clamp<std::size_t>(att_mtu, 23, 517) - 3)),
      scans_(admission_, nullptr, 1), controls_(admission_, nullptr, 2),
      transfers_(admission_, &pool, 2), notifications_(admission_, &pool, 1),
      fences_(admission_, nullptr, 1) {}

bool ScriptedBle::advertise(const Bytes &advertisement) noexcept {
    Advertisement next;
    return next.assign(advertisement.data(), advertisement.size()) && advertisements_.push(next);
}

bool ScriptedBle::set_value(const hal::BleCharacteristic &attribute, const Bytes &data) {
    Value next;
    if (!next.assign(data.data(), data.size())) {
        return false;
    }
    if (auto *known = find(attribute)) {
        known->value = next;
    } else {
        attributes_.push_back({attribute, next});
    }
    return true;
}

std::optional<ScriptedBle::Bytes>
ScriptedBle::value(const hal::BleCharacteristic &attribute) const {
    const auto found = std::find_if(attributes_.begin(), attributes_.end(),
                                    [&](const auto &known) { return same(known.id, attribute); });
    if (found == attributes_.end()) {
        return std::nullopt;
    }
    const auto *bytes = found->value.bytes.data();
    return Bytes(bytes, bytes + found->value.size);
}

bool ScriptedBle::notify(const hal::BleCharacteristic &attribute, const Bytes &data) noexcept {
    auto *known = find(attribute);
    Value next;
    return known != nullptr && known->notifying && data.size() <= transfer_limit_ &&
           next.assign(data.data(), data.size()) && known->notifications.push(next);
}

// Every loss of the link ends here. A scripted failure, a checkpoint and lose_link all drop the
// subscriptions and end the operations that needed the link.
void ScriptedBle::lose_link() noexcept {
    if (link_ == 0) {
        return;
    }
    close_link();
    const auto now = clock_.now();
    controls_.finish_if(kAll, Status::disconnected, now);
    transfers_.finish_if(kAll, Status::disconnected, now);
    notifications_.finish_if(kAll, Status::disconnected, now);
}

void ScriptedBle::close_link() noexcept {
    link_ = 0;
    for (auto &attribute : attributes_) {
        attribute.notifying = false;
        attribute.notifications.clear();
    }
}

// The generation of the link, or of the connect that is still pending. Zero without either: only
// a connect can be pending while there is no link.
std::uint64_t ScriptedBle::live_generation() noexcept {
    if (link_ != 0) {
        return link_;
    }
    return controls_.pending() != nullptr ? attempted_ : 0;
}

// A newer scan or connect has to wait for the older link and everything it still has to return.
bool ScriptedBle::occupied(std::uint64_t generation) const noexcept {
    const hal::Generation older{generation - 1};
    return (link_ != 0 && link_ < generation) || !controls_.drained(older) ||
           !transfers_.drained(older) || !notifications_.drained(older);
}

ScriptedBle::Attribute *ScriptedBle::find(const hal::BleCharacteristic &attribute) noexcept {
    const auto found = std::find_if(attributes_.begin(), attributes_.end(),
                                    [&](const auto &known) { return same(known.id, attribute); });
    return found == attributes_.end() ? nullptr : &*found;
}

Status ScriptedBle::link_status(const hal::Request &request,
                                hal::MonotonicTime now) const noexcept {
    const auto admitted = admission_.check(request, now);
    if (admitted != Status::ok) {
        return admitted;
    }
    return link_ != 0 && link_ == request.operation.generation.value ? Status::ok
                                                                     : Status::disconnected;
}

template <typename Queue, typename Event>
Status ScriptedBle::exchange(Queue &queue, const hal::Request &request, Exchange work,
                             hal::Buffer buffer, hal::Receiver<Event> receiver) noexcept {
    const auto now = clock_.now();
    const auto status = queue.submit(request, receiver, buffer, work, now);
    if (status == Status::ok) {
        static_cast<ScriptedWork &>(queue.newest().work) = scripted_work(script.next(), now);
    }
    return status;
}

Status ScriptedBle::scan(hal::Request request,
                         hal::Receiver<hal::BleScanResult> receiver) noexcept {
    const auto now = clock_.now();
    const auto admitted = admission_.check(request, now);
    if (admitted == Status::ok && occupied(request.operation.generation.value)) {
        return Status::busy;
    }
    const auto status = scans_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        scans_.newest().work = scripted_work(script.next(), now);
    }
    return status;
}

Status ScriptedBle::connect(hal::Request request, hal::BlePeer peer,
                            hal::Receiver<hal::Completion> receiver) noexcept {
    const auto generation = request.operation.generation.value;
    if (const auto admitted = admission_.check(request, clock_.now()); admitted != Status::ok) {
        return admitted;
    }
    if (generation <= attempted_) {
        return Status::invalid; // One connect per generation, even after a failure.
    }
    if (occupied(generation)) {
        return Status::busy;
    }
    const auto status = exchange(controls_, request, {{}, Kind::connect, {}, peer}, {}, receiver);
    attempted_ = status == Status::ok ? generation : attempted_;
    return status;
}

Status ScriptedBle::read(hal::Request request, const hal::BleCharacteristic &attribute,
                         hal::Buffer output,
                         hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const auto status = link_status(request, clock_.now());
    return status == Status::ok
               ? exchange(transfers_, request, {{}, Kind::read, attribute, {}}, output, receiver)
               : status;
}

Status ScriptedBle::write(hal::Request request, const hal::BleCharacteristic &attribute,
                          hal::Buffer input,
                          hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    if (const auto status = link_status(request, clock_.now()); status != Status::ok) {
        return status;
    }
    if (input.bytes > transfer_limit_) {
        return Status::invalid;
    }
    return exchange(transfers_, request, {{}, Kind::write, attribute, {}}, input, receiver);
}

Status ScriptedBle::set_notifications(hal::Request request, const hal::BleCharacteristic &attribute,
                                      bool enabled,
                                      hal::Receiver<hal::Completion> receiver) noexcept {
    const auto kind = enabled ? Kind::subscribe : Kind::unsubscribe;
    const auto status = link_status(request, clock_.now());
    return status == Status::ok
               ? exchange(controls_, request, {{}, kind, attribute, {}}, {}, receiver)
               : status;
}

Status ScriptedBle::next_notification(hal::Request request, const hal::BleCharacteristic &attribute,
                                      hal::Buffer output,
                                      hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const auto now = clock_.now();
    if (const auto status = link_status(request, now); status != Status::ok) {
        return status;
    }
    const auto *known = find(attribute);
    if (known == nullptr || !known->notifying) {
        return Status::invalid;
    }
    // Waiting for the peer is not an exchange, so it neither uses the script nor counts.
    return notifications_.submit(request, receiver, output, {{}, Kind::read, attribute, {}}, now);
}

Status ScriptedBle::disconnect(hal::Request request, hal::Generation through,
                               hal::Receiver<hal::Completion> receiver) noexcept {
    if (through.value == 0 || request.operation.generation.value <= through.value) {
        return Status::invalid;
    }
    const auto now = clock_.now();
    const auto admitted = admission_.check(request, now);
    if (admitted == Status::ok &&
        Admission::strands(request.operation, live_generation(), through)) {
        return Status::invalid;
    }
    const auto status = fences_.submit(request, receiver, {}, {}, now);
    if (status == Status::ok) {
        cancel(through);
    }
    return status;
}

void ScriptedBle::cancel(hal::Generation through) noexcept {
    const auto now = clock_.now();
    admission_.retire(through);
    if (link_ <= through.value) {
        close_link();
    }
    scans_.cancel(through, now);
    controls_.cancel(through, now);
    transfers_.cancel(through, now);
    notifications_.cancel(through, now);
    fences_.cancel(through, now);
}

template <typename Effect> Status ScriptedBle::perform(Effect effect) noexcept {
    const auto lost = loss_ && loss_->exchange == exchanges_;
    ++exchanges_;
    if (lost && loss_->checkpoint == BleLoss::Checkpoint::before_effect) {
        lose_link();
        return Status::disconnected;
    }
    const auto status = effect();
    if (lost) {
        lose_link();
        return Status::disconnected;
    }
    return status;
}

Status ScriptedBle::control(const Exchange &work) noexcept {
    if (work.kind == Kind::connect) {
        if (!same(work.peer, peer_)) {
            return Status::not_found;
        }
        link_ = attempted_;
        return Status::ok;
    }
    return perform([&] {
        auto *attribute = find(work.attribute);
        if (attribute == nullptr) {
            return Status::not_found;
        }
        if (work.kind == Kind::subscribe) {
            attribute->notifying = true;
        } else {
            silence(*attribute);
        }
        return Status::ok;
    });
}

// A later subscription must not see notifications of this one.
void ScriptedBle::silence(Attribute &attribute) noexcept {
    attribute.notifying = false;
    attribute.notifications.clear();
    notifications_.finish_if(
        [&attribute](const auto &entry) { return same(entry.work.attribute, attribute.id); },
        Status::cancelled, clock_.now());
}

Status ScriptedBle::access(const Transfers::Entry &entry, hal::BufferCompletion &event) noexcept {
    return perform([&] {
        auto *attribute = find(entry.work.attribute);
        if (attribute == nullptr) {
            return Status::not_found;
        }
        auto *data = transfers_.data(entry);
        if (entry.work.kind == Kind::read) {
            return copy_out(attribute->value, entry.buffer, data, event);
        }
        if (!attribute->value.assign(data, entry.buffer.bytes)) {
            return Status::invalid; // Unreachable, admission is stricter.
        }
        event.bytes = entry.buffer.bytes;
        return Status::ok;
    });
}

void ScriptedBle::deliver_notification() noexcept {
    notifications_.expire(clock_.now());
    auto *entry = notifications_.pending();
    if (entry == nullptr) {
        return;
    }
    auto &queue = find(entry->work.attribute)->notifications;
    if (!queue.empty()) {
        hal::BufferCompletion event{};
        const auto status =
            copy_out(queue.front(), entry->buffer, notifications_.data(*entry), event);
        if (notifications_.finish(*entry, status, clock_.now(), event) != Status::timed_out) {
            queue.pop();
        }
    }
}

void ScriptedBle::answer_scan() noexcept {
    const auto now = clock_.now();
    scans_.expire(now);
    auto *search = scans_.pending();
    if (search != nullptr && now.us >= search->work.ready_us &&
        (search->work.status != Status::ok || !advertisements_.empty())) {
        hal::BleScanResult event{};
        if (search->work.status == Status::ok) {
            const auto &data = advertisements_.front();
            event.peer = peer_;
            event.bytes = static_cast<std::uint8_t>(data.size);
            event.advertisement = data.bytes;
        }
        if (scans_.finish(*search, search->work.status, clock_.now(), event) == Status::ok) {
            advertisements_.pop();
        }
    }
}

void ScriptedBle::poll() noexcept {
    const auto fail = [this](Status status) noexcept {
        if (status == Status::disconnected) {
            lose_link();
        }
    };
    answer_scan();
    answer_ready<hal::Completion>(
        controls_, clock_,
        [this](const auto &entry, hal::Completion &) noexcept { return control(entry.work); },
        fail);
    controls_.visit_outcomes([this](const auto &entry, Status status) noexcept {
        if (entry.work.kind == Kind::connect && status != Status::ok) {
            lose_link(); // It came up after the deadline.
        }
    });
    answer_ready<hal::BufferCompletion>(
        transfers_, clock_,
        [this](const auto &entry, hal::BufferCompletion &event) noexcept {
            return access(entry, event);
        },
        fail);
    deliver_notification();
    scans_.dispatch();
    controls_.dispatch();
    transfers_.dispatch();
    notifications_.dispatch();
    // Accepting a fence already closed the link if it covers it. The fence is complete once the
    // affected callbacks, which can take a while, have returned.
    fences_.finish_if(kAll, Status::ok, clock_.now());
    fences_.dispatch();
}

} // namespace mikrobi::host
