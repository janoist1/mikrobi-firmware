#ifndef MIKROBI_DESKTOP_HPP
#define MIKROBI_DESKTOP_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mikrobi/contract/contract.hpp"
#include "mikrobi/hal/buttons.hpp"
#include "mikrobi/hal/display.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"

union SDL_Event;

namespace mikrobi::desktop {

struct Size {
    int width;
    int height;
};

// The storage is allocated once, with the size. Copies between frames of one size reuse it.
struct Frame {
    Frame() = default;
    explicit Frame(Size size)
        : width(size.width), height(size.height),
          pixels(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height)) {}
    int width = 0;
    int height = 0;
    std::vector<std::uint16_t> pixels;
    hal::MonotonicTime at{};

    // FNV-1a 32 over the whole raster in row order, low byte first per RGB565 word.
    // Time is metadata. Compute on demand, outside the transfer path.
    std::uint32_t digest() const noexcept;
};

// Composition keeps this contiguous pool live until drain. Slot n starts at n * slot_bytes.
// Only the accepted strip is loaned. Callers must leave that slot untouched until notify.
struct PixelPool {
    const std::byte *data;
    std::uint16_t id;
    std::uint16_t slots;
    std::uint32_t slot_bytes;
};

// Main thread only. Draw borrows a stable snapshot until return. Release may run only
// after draw returns, even if close was requested during the call.
class Video {
  public:
    virtual ~Video() = default;
    // Every pump checks close, quit and exposure independently of keyboard backpressure.
    // Close takes priority. Leave keyboard events queued in their original order.
    virtual bool poll_window(SDL_Event &) noexcept { return false; }
    // On success sample SDL's nanosecond clock after dequeue. Only the producer
    // polls events. Leave queued events with SDL until the owner re-arms a read.
    virtual bool poll_event(SDL_Event &, std::uint64_t &) noexcept { return false; }
    virtual bool draw(const Frame &frame) noexcept = 0;
    virtual void release() noexcept = 0;
};

// One writer, one main-thread reader and one exchange slot. Only exchange transfers
// ownership. A new complete snapshot supersedes an unread one, never the active draw.
class Window {
  public:
    Window(Video &video, Size size)
        : video_(video), frames_{Frame(size), Frame(size), Frame(size)} {}
    // One snapshot per HAL strip, with no visual frame boundary. Count superseded
    // snapshots, failed initial draws and the unread snapshot discarded on close.
    std::uint64_t undrawn_strip_snapshots() const noexcept { return undrawn_.load(); }

  private:
    friend class Desktop;
    friend class Screen;
    void publish(const Frame &frame) noexcept;
    bool draw(bool exposed) noexcept;
    void release() noexcept;
    // Owner after main-thread release. Account for the last unread publication.
    void discard() noexcept;

    Video &video_;
    std::array<Frame, 3> frames_;
    static constexpr unsigned ready = 4;
    unsigned writer_ = 0;
    unsigned reader_ = 1;
    std::atomic<unsigned> middle_{2};
    std::atomic<std::uint64_t> undrawn_{0};
};

namespace detail {
// Owner only. One accepted request per port. Rejection changes nothing. Cancellation
// commits the first terminal status and poll alone releases the receiver.
template <class Event> class Pending {
  public:
    Pending(const hal::MonotonicClock &clock, const std::atomic<bool> &closing) noexcept
        : clock_(clock), closing_(closing) {}
    Pending(const Pending &) = delete;
    Pending &operator=(const Pending &) = delete;
    ~Pending() { MIKROBI_INVARIANT(!active()); }

    hal::Status admit(const hal::Request &request, hal::Receiver<Event> receiver) noexcept;
    // True when the retirement fence advances through the latest generation.
    bool cancel(hal::Generation through) noexcept;
    std::uint64_t last_generation() const noexcept { return last_.operation.generation.value; }
    bool active() const noexcept { return receiver_.notify != nullptr; }
    hal::Status status() const noexcept;
    void finish(hal::Status result, Event event) noexcept;

  private:
    const hal::MonotonicClock &clock_;
    const std::atomic<bool> &closing_;
    hal::Request last_{};
    hal::Receiver<Event> receiver_{};
    std::uint64_t retired_ = 0;
    hal::Status terminal_ = hal::Status::ok;
};
} // namespace detail

class Screen final : public hal::Display {
  public:
    // A window has to have the same size.
    Screen(const hal::MonotonicClock &clock, const std::atomic<bool> &closing, PixelPool pool,
           Size size, Window *window)
        : pending_(clock, closing), clock_(clock), pool_(pool), window_(window),
          frames_{Frame(size), Frame(size)} {
        MIKROBI_REQUIRE(pool.data && pool.slots && pool.slot_bytes);
    }
    hal::Status present(hal::Request request, hal::DisplayStrip strip,
                        hal::Receiver<hal::BufferCompletion> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;
    // Owner view. Each completed strip updates a persistent, initially black raster.
    const Frame &frame() const noexcept { return frames_[current_]; }

  private:
    detail::Pending<hal::BufferCompletion> pending_;
    const hal::MonotonicClock &clock_;
    PixelPool pool_;
    Window *window_;
    hal::DisplayStrip strip_{};
    std::array<Frame, 2> frames_;
    unsigned current_ = 0;
    void copy_strip(Frame &target) const noexcept;
};

// Space (start), Return (stop) and Escape (abort) operate the same physical primary
// switch. FW-020 interprets its edges in session context. Hold duration is the interval
// between press and release. Arrows are independent volume switches.
enum class Key { space, enter, escape, up, down };

class Keyboard final : public hal::Buttons {
  public:
    Keyboard(const hal::MonotonicClock &clock, const std::atomic<bool> &closing) noexcept
        : pending_(clock, closing), clock_(clock) {}
    hal::Status next(hal::Request request,
                     hal::Receiver<hal::ButtonEvent> receiver) noexcept override;
    void poll() noexcept override;
    void cancel(hal::Generation through) noexcept override;

    // One producer (script OR window). Repeats and duplicate transitions have no effect.
    // Scripts re-arm immediately after poll. Two injected edges on one read report
    // overrun. SDL retains queued keys across a same-generation re-arm. Cancellation
    // and a new generation fence older input by its original local observation time.
    void key(Key code, bool down, bool repeat = false, std::uint64_t age_us = 0) noexcept;
    void release_all(std::uint64_t age_us = 0) noexcept;

  private:
    friend class Desktop;
    // Only the owner advances consumed_. Keep a delivered edge unread until re-arm.
    bool unread() const noexcept { return written_.load() != consumed_.load(); }
    void fence_input() noexcept;
    std::atomic<std::uint64_t> earliest_us_{0};
    detail::Pending<hal::ButtonEvent> pending_;
    const hal::MonotonicClock &clock_;
    bool primary_held() const noexcept;
    std::array<bool, 5> held_{};
    std::array<hal::ButtonEvent, 2> edges_{};
    std::atomic<unsigned> written_{0};
    std::atomic<unsigned> consumed_{0};
};

// Provision before starting either context. The shared clock must support concurrent
// reads in window mode. Only the owner calls HAL methods and poll. Main thread calls
// event and pump. Either may request close. Join both before destroying dependencies.
class Desktop {
  private:
    std::atomic<bool> closing_{false};
    std::atomic<bool> released_{false};
    bool shutdown_ = false;
    bool exposed_ = false;
    Window *window_;

  public:
    Desktop(const hal::MonotonicClock &clock, PixelPool pool, Size size, Window *window = nullptr)
        : window_(window), screen(clock, closing_, pool, size, window), buttons(clock, closing_) {}
    Screen screen;
    Keyboard buttons;

    // Pass SDL_GetTicksNS at dequeue. Zero keeps synthetic events on the injected clock.
    void event(const SDL_Event &input, std::uint64_t ticks_ns = 0) noexcept;
    void request_close() noexcept { closing_.store(true); }
    // A failed draw requests desktop shutdown, just like a close event. Pump through
    // false. Main-thread resources are then released exactly once.
    bool pump() noexcept;
    // Poll through true. This one-shot shutdown event follows all terminal callbacks
    // and video release. The owner never waits for a stalled presenter.
    bool poll() noexcept;
};

} // namespace mikrobi::desktop
#endif
