#include "desktop.hpp"

#include <SDL3/SDL_events.h>
#include <algorithm>
#include <cstring>

namespace mikrobi::desktop {
using hal::Button;
using hal::ButtonEdge;
using hal::ButtonEvent;
using hal::Status;

static_assert(std::atomic<unsigned>::is_always_lock_free);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

std::uint32_t Frame::digest() const noexcept {
    std::uint32_t hash = 2166136261U;
    for (auto pixel : pixels) {
        hash = (hash ^ (pixel & 255U)) * 16777619U;
        hash = (hash ^ (pixel >> 8U)) * 16777619U;
    }
    return hash;
}

void Window::publish(const Frame &frame) noexcept {
    MIKROBI_REQUIRE(writer_ < frames_.size());
    frames_[writer_] = frame;
    const auto previous = middle_.exchange(writer_ | ready);
    writer_ = previous & ~ready;
    if ((previous & ready) != 0) {
        ++undrawn_;
    }
    MIKROBI_ENSURE(writer_ < frames_.size());
}

bool Window::draw(bool exposed) noexcept {
    if ((middle_.load() & ready) == 0) {
        return !exposed || video_.draw(frames_[reader_]);
    }
    // Only the reader can clear ready. A racing publish can only replace the snapshot.
    const auto latest = middle_.exchange(reader_);
    MIKROBI_INVARIANT((latest & ready) != 0);
    reader_ = latest & ~ready;
    MIKROBI_INVARIANT(reader_ < frames_.size());
    if (reader_ >= frames_.size()) {
        return false;
    }
    if (!video_.draw(frames_[reader_])) {
        ++undrawn_;
        return false;
    }
    return true;
}

void Window::release() noexcept { video_.release(); }

void Window::discard() noexcept {
    if ((middle_.fetch_and(~ready) & ready) != 0) {
        ++undrawn_;
    }
}

namespace detail {
template <class Event>
Status Pending<Event>::admit(const hal::Request &request, hal::Receiver<Event> receiver) noexcept {
    const auto op = request.operation;
    const auto generation = op.generation.value;
    if (closing_.load()) {
        return Status::unavailable;
    }
    if (generation == 0 || op.sequence == 0 || !receiver.notify) {
        return Status::invalid;
    }
    if (generation <= retired_ || generation < last_generation()) {
        return Status::stale;
    }
    if (generation == last_generation() && op.sequence <= last_.operation.sequence) {
        return Status::invalid;
    }
    if (request.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    if (active()) {
        return Status::busy;
    }
    last_ = request;
    receiver_ = receiver;
    terminal_ = Status::ok;
    MIKROBI_ENSURE(active());
    return Status::ok;
}

template <class Event> Status Pending<Event>::status() const noexcept {
    MIKROBI_REQUIRE(active());
    if (terminal_ != Status::ok) {
        return terminal_;
    }
    if (last_.deadline.expired(clock_.now())) {
        return Status::timed_out;
    }
    return closing_.load() ? Status::cancelled : Status::ok;
}

template <class Event> bool Pending<Event>::cancel(hal::Generation through) noexcept {
    const bool retiring = through.value > retired_ && through.value >= last_generation();
    retired_ = std::max(retired_, through.value);
    if (active() && last_generation() <= retired_ && terminal_ == Status::ok) {
        terminal_ = last_.deadline.expired(clock_.now()) ? Status::timed_out : Status::cancelled;
    }
    MIKROBI_ENSURE(retired_ >= through.value);
    return retiring;
}

template <class Event> void Pending<Event>::finish(Status result, Event event) noexcept {
    MIKROBI_REQUIRE(active());
    event.result = {last_.operation, result};
    const auto receiver = receiver_;
    receiver_ = {};
    MIKROBI_ENSURE(!active());
    receiver.notify(receiver.context, event);
}
} // namespace detail

Status Screen::present(hal::Request request, hal::DisplayStrip strip,
                       hal::Receiver<hal::BufferCompletion> receiver) noexcept {
    const auto handle = strip.pixels.handle;
    if (handle.pool != pool_.id || handle.slot >= pool_.slots ||
        strip.pixels.bytes > pool_.slot_bytes || !strip.valid_extent() ||
        strip.x + strip.width > frame().width || strip.y + strip.height > frame().height) {
        return Status::invalid;
    }
    const auto status = pending_.admit(request, receiver);
    if (status == Status::ok) {
        strip_ = strip;
    }
    return status;
}

void Screen::copy_strip(Frame &target) const noexcept {
    MIKROBI_REQUIRE(strip_.valid_extent());
    const auto slot = static_cast<std::size_t>(strip_.pixels.handle.slot);
    const auto *source = pool_.data + slot * pool_.slot_bytes;
    for (std::size_t row = 0; row < strip_.height; ++row) {
        const auto line = (row + strip_.y) * static_cast<std::size_t>(target.width);
        auto *dest = target.pixels.data() + line + strip_.x;
        std::memcpy(dest, source + row * strip_.stride_bytes, strip_.width * sizeof(*dest));
    }
}

void Screen::cancel(hal::Generation through) noexcept { pending_.cancel(through); }

void Screen::poll() noexcept {
    if (!pending_.active()) {
        return;
    }
    auto result = pending_.status();
    if (result == Status::ok) {
        // Stage the update so expiry during the copy leaves the last good raster intact.
        auto &next = frames_[1 - current_];
        next = frame();
        copy_strip(next);
        next.at = clock_.now();
        result = pending_.status();
        if (result == Status::ok) {
            current_ = 1 - current_;
            if (window_) {
                window_->publish(next);
            }
        }
    }
    const auto pixels = strip_.pixels;
    strip_ = {};
    pending_.finish(result, {{}, pixels.handle, result == Status::ok ? pixels.bytes : 0U});
}

void Keyboard::fence_input() noexcept {
    // The owner cannot flush SDL on its thread. Publish the observation cutoff
    // before freeing the producer to dequeue more input.
    earliest_us_.store(clock_.now().us);
    consumed_.store(written_.load());
}

Status Keyboard::next(hal::Request request, hal::Receiver<ButtonEvent> receiver) noexcept {
    const auto previous = pending_.last_generation();
    const auto result = pending_.admit(request, receiver);
    if (result == Status::ok) {
        if (pending_.last_generation() != previous) {
            fence_input();
        } else {
            consumed_.store(written_.load());
        }
    }
    return result;
}

bool Keyboard::primary_held() const noexcept {
    return held_[static_cast<std::size_t>(Key::space)] ||
           held_[static_cast<std::size_t>(Key::enter)] ||
           held_[static_cast<std::size_t>(Key::escape)];
}

void Keyboard::key(Key code, bool down, bool repeat, std::uint64_t age_us) noexcept {
    const auto index = static_cast<std::size_t>(code);
    if (repeat || index >= held_.size() || held_[index] == down) {
        return;
    }
    const auto now = clock_.now().us;
    if (age_us > now || now - age_us < earliest_us_.load()) {
        // A discarded release must still unlatch a previously delivered press.
        if (!down) {
            held_[index] = false;
        }
        return;
    }
    const bool primary_before = primary_held();
    held_[index] = down;
    Button button = Button::primary;
    if (code == Key::up) {
        button = Button::volume_up;
    } else if (code == Key::down) {
        button = Button::volume_down;
    } else if (primary_before == primary_held()) {
        return;
    }

    // The producer cannot recycle a slot until the owner advances consumed_.
    const auto end = written_.load();
    if (end - consumed_.load() < edges_.size()) {
        const hal::MonotonicTime observed{now - age_us};
        edges_[end % edges_.size()] = {
            {}, observed, button, down ? ButtonEdge::pressed : ButtonEdge::released};
        written_.store(end + 1U);
    }
}

void Keyboard::release_all(std::uint64_t age_us) noexcept {
    for (std::size_t i = 0; i < held_.size(); ++i) {
        key(static_cast<Key>(i), false, false, age_us);
    }
}

void Keyboard::cancel(hal::Generation through) noexcept {
    if (pending_.cancel(through)) {
        fence_input();
    }
}

void Keyboard::poll() noexcept {
    if (!pending_.active()) {
        return;
    }
    auto start = consumed_.load();
    const auto end = written_.load();
    MIKROBI_INVARIANT(end - start <= edges_.size());
    // A producer can pass the timestamp check just before a generation change
    // and finish publishing after it. Only inspect the bounded snapshot above.
    while (start != end && edges_[start % edges_.size()].observed_at.us < earliest_us_.load()) {
        consumed_.store(++start);
    }
    const auto count = end - start;
    const auto status = pending_.status();
    if (status != Status::ok) {
        pending_.finish(status, {});
    } else if (count > 1) {
        pending_.finish(Status::io_error, {});
    } else if (count == 1) {
        pending_.finish(Status::ok, edges_[start % edges_.size()]);
    }
}

void Desktop::event(const SDL_Event &input, std::uint64_t ticks_ns) noexcept {
    // The SDL and HAL clock origins can differ. Only elapsed time crosses domains.
    const auto age_us = [ticks_ns](std::uint64_t stamp) {
        return (ticks_ns - std::min(ticks_ns, stamp)) / 1000;
    };
    if (input.type == SDL_EVENT_QUIT || input.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        request_close();
    } else if (input.type == SDL_EVENT_WINDOW_EXPOSED) {
        exposed_ = true;
    } else if (input.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        buttons.release_all(age_us(input.window.timestamp));
    } else if (input.type == SDL_EVENT_KEY_DOWN || input.type == SDL_EVENT_KEY_UP) {
        constexpr std::array codes{SDL_SCANCODE_SPACE, SDL_SCANCODE_RETURN, SDL_SCANCODE_ESCAPE,
                                   SDL_SCANCODE_UP, SDL_SCANCODE_DOWN};
        const auto it = std::find(codes.begin(), codes.end(), input.key.scancode);
        if (it != codes.end()) {
            buttons.key(static_cast<Key>(it - codes.begin()), input.type == SDL_EVENT_KEY_DOWN,
                        input.key.repeat, age_us(input.key.timestamp));
        }
    }
}

bool Desktop::pump() noexcept {
    MIKROBI_REQUIRE(window_ != nullptr);
    SDL_Event input{};
    if (!closing_.load() && window_->video_.poll_window(input)) {
        event(input);
    }
    std::uint64_t ticks_ns = 0;
    for (unsigned i = 0; i < 64 && !closing_.load() && !buttons.unread(); ++i) {
        if (!window_->video_.poll_event(input, ticks_ns)) {
            break;
        }
        event(input, ticks_ns);
    }
    if (!closing_.load() && !window_->draw(exposed_)) {
        request_close();
    }
    exposed_ = false;
    if (!closing_.load()) {
        return true;
    }
    if (!released_.load()) {
        window_->release();
        released_.store(true);
    }
    return false;
}

bool Desktop::poll() noexcept {
    // A close racing either poll needs one more drain pass before shutdown.
    const bool draining = closing_.load();
    screen.poll();
    buttons.poll();
    if (shutdown_ || !draining || (window_ && !released_.load())) {
        return false;
    }
    if (window_) {
        window_->discard();
    }
    shutdown_ = true;
    return true;
}

} // namespace mikrobi::desktop
