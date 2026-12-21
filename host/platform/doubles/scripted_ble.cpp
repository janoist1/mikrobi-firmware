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

Status copy_out(const std::vector<std::uint8_t> &value, hal::Buffer buffer, std::uint8_t *output,
                hal::BufferCompletion &event) noexcept {
    if (value.size() > buffer.bytes) {
        return Status::no_space;
    }
    std::copy(value.begin(), value.end(), output);
    event.bytes = static_cast<std::uint32_t>(value.size());
    return Status::ok;
}

constexpr auto kAll = [](const auto &) { return true; };

} // namespace

BleLoss BleLoss::seeded(std::uint32_t seed, std::size_t exchanges) {
    std::mt19937 random(seed);
    const auto exchange = random() % exchanges;
    return {exchange, random() % 2 == 0 ? Checkpoint::before_effect : Checkpoint::after_effect};
}

ScriptedBle::ScriptedBle(BufferPool &pool, const hal::MonotonicClock &clock, hal::BlePeer peer)
    : clock_(clock), peer_(peer), scans_(admission_, nullptr, 1), controls_(admission_, nullptr, 2),
      transfers_(admission_, &pool, 2), notifications_(admission_, &pool, 1),
      fences_(admission_, nullptr, 1) {}

void ScriptedBle::advertise(const Bytes &advertisement) {
    MIKROBI_REQUIRE(advertisement.size() <= hal::BleScanResult{}.advertisement.size());
    advertisements_.push_back(advertisement);
}

void ScriptedBle::set_value(const hal::BleCharacteristic &attribute, Bytes data) {
    if (auto *known = find(attribute)) {
        known->value = std::move(data);
    } else {
        attributes_.push_back({attribute, std::move(data), false, {}});
    }
}

const ScriptedBle::Bytes *
ScriptedBle::value(const hal::BleCharacteristic &attribute) const noexcept {
    const auto found = std::find_if(attributes_.begin(), attributes_.end(),
                                    [&](const auto &known) { return same(known.id, attribute); });
    return found == attributes_.end() ? nullptr : &found->value;
}

void ScriptedBle::notify(const hal::BleCharacteristic &attribute, Bytes data) {
    auto *known = find(attribute);
    MIKROBI_REQUIRE(known != nullptr);
    if (known != nullptr && known->notifying) {
        MIKROBI_REQUIRE(known->notifications.size() < notification_capacity);
        known->notifications.push_back(std::move(data));
    }
}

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
    if (link_ != 0 || controls_.pending() != nullptr) {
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
    const auto status = link_status(request, clock_.now());
    return status == Status::ok
               ? exchange(transfers_, request, {{}, Kind::write, attribute, {}}, input, receiver)
               : status;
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
    const auto status = fences_.submit(request, receiver, {}, {}, clock_.now());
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
    if (link_ == 0) {
        return Status::disconnected;
    }
    const auto lost = loss_ && loss_->exchange == exchanges_;
    ++exchanges_;
    if (lost && loss_->checkpoint == BleLoss::Checkpoint::before_effect) {
        close_link();
        return Status::disconnected;
    }
    const auto status = effect();
    if (lost) {
        close_link();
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
        attribute->notifying = work.kind == Kind::subscribe;
        return Status::ok;
    });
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
        attribute->value.assign(data, data + entry.buffer.bytes);
        event.bytes = entry.buffer.bytes;
        return Status::ok;
    });
}

void ScriptedBle::deliver_notification(hal::MonotonicTime now) noexcept {
    notifications_.expire(now);
    auto *entry = notifications_.pending();
    if (entry == nullptr) {
        return;
    }
    auto &queue = find(entry->work.attribute)->notifications;
    if (!queue.empty()) {
        hal::BufferCompletion event{};
        const auto status =
            copy_out(queue.front(), entry->buffer, notifications_.data(*entry), event);
        queue.pop_front();
        notifications_.finish(*entry, status, now, event);
    }
}

void ScriptedBle::answer_scan(hal::MonotonicTime now) noexcept {
    scans_.expire(now);
    auto *search = scans_.pending();
    if (search != nullptr && now.us >= search->work.ready_us &&
        (search->work.status != Status::ok || !advertisements_.empty())) {
        hal::BleScanResult event{};
        if (search->work.status == Status::ok) {
            const auto &bytes = advertisements_.front();
            event.peer = peer_;
            event.bytes = static_cast<std::uint8_t>(bytes.size());
            std::copy(bytes.begin(), bytes.end(), event.advertisement.begin());
            advertisements_.pop_front();
        }
        scans_.finish(*search, search->work.status, now, event);
    }
}

void ScriptedBle::poll() noexcept {
    const auto now = clock_.now();
    answer_scan(now);
    const auto linked = link_ != 0;
    answer_ready<hal::Completion>(
        controls_, now,
        [this](const auto &entry, hal::Completion &) noexcept { return control(entry.work); });
    answer_ready<hal::BufferCompletion>(
        transfers_, now, [this](const auto &entry, hal::BufferCompletion &event) noexcept {
            return access(entry, event);
        });
    if (linked && link_ == 0) {
        transfers_.finish_if(kAll, Status::disconnected, now);
        controls_.finish_if(kAll, Status::disconnected, now);
        notifications_.finish_if(kAll, Status::disconnected, now);
    }
    deliver_notification(now);
    fences_.finish_if(kAll, Status::ok, now);
    scans_.dispatch();
    controls_.dispatch();
    transfers_.dispatch();
    notifications_.dispatch();
    fences_.dispatch();
}

} // namespace mikrobi::host
