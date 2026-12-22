#ifndef MIKROBI_TESTS_FW061_SUPPORT_HPP
#define MIKROBI_TESTS_FW061_SUPPORT_HPP

#include <sys/resource.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "clocks.hpp"
#include "mikrobi/hal/monotonic_clock.hpp"
#include "operation_queue.hpp"

namespace mikrobi::test {

constexpr std::uint64_t kLate = 1'000'000'000;

constexpr hal::Request request(std::uint64_t generation, std::uint64_t sequence,
                               std::uint64_t due_us = kLate) noexcept {
    return {{{generation}, sequence}, {{due_us}}};
}

// Records every callback, so a duplicate shows up as an extra event.
template <typename Event> struct Events {
    std::vector<Event> all;

    hal::Receiver<Event> receiver() noexcept {
        return {this, [](void *context, const Event &event) noexcept {
                    static_cast<Events *>(context)->all.push_back(event);
                }};
    }
    std::size_t count() const noexcept { return all.size(); }
    hal::Status status(std::size_t index) const {
        return host::completion_of(all.at(index)).status;
    }
};

// A callback that takes until `until_us`, for drains that outlast a deadline.
template <typename Event> struct SlowEvents {
    host::SteppedClock &clock;
    std::uint64_t until_us;
    std::size_t count = 0;

    hal::Receiver<Event> receiver() noexcept {
        return {this, [](void *context, const Event &) noexcept {
                    auto &self = *static_cast<SlowEvents *>(context);
                    const auto now = self.clock.now().us;
                    self.clock.advance(self.until_us > now ? self.until_us - now : 0);
                    ++self.count;
                }};
    }
};

inline void fill(host::BufferPool &pool, hal::Buffer buffer, const std::string &text) {
    auto *data = pool.core_data(buffer.handle);
    std::copy(text.begin(), text.end(), data);
}

inline std::string text(host::BufferPool &pool, const hal::BufferCompletion &event) {
    const auto *data = pool.core_data(event.buffer);
    return {data, data + event.bytes};
}

inline hal::Buffer slot(const host::BufferPool &pool, std::uint16_t index, std::size_t bytes) {
    return {pool.buffer(index).handle, static_cast<std::uint32_t>(bytes)};
}

// Virtual time that also passes with every reading, as if each call took a while.
class TickingClock final : public hal::MonotonicClock {
  public:
    void tick(std::uint64_t us) noexcept { tick_us_ = us; }
    hal::MonotonicTime now() const noexcept override {
        const auto now = us_;
        us_ += tick_us_;
        return {now};
    }
    void advance(std::uint64_t us) noexcept { us_ += us; }

  private:
    mutable std::uint64_t us_ = 0;
    std::uint64_t tick_us_ = 0;
};

// The process has no free file descriptor for a while. Open ones keep working.
class NoNewDescriptors {
  public:
    NoNewDescriptors() {
        if (::getrlimit(RLIMIT_NOFILE, &before_) != 0 || !set(0)) {
            std::abort();
        }
    }
    ~NoNewDescriptors() { set(before_.rlim_cur); }
    NoNewDescriptors(const NoNewDescriptors &) = delete;
    NoNewDescriptors &operator=(const NoNewDescriptors &) = delete;

  private:
    bool set(rlim_t soft) const {
        const rlimit limit{soft, before_.rlim_max};
        return ::setrlimit(RLIMIT_NOFILE, &limit) == 0;
    }
    rlimit before_{};
};

// A private directory without symlinks in its path. TMPDIR itself is a link on macOS.
class TempDirectory {
  public:
    TempDirectory() {
        auto pattern =
            (std::filesystem::canonical(std::filesystem::temp_directory_path()) / "fw061-XXXXXX")
                .string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            std::abort();
        }
        path_ = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TempDirectory(const TempDirectory &) = delete;
    TempDirectory &operator=(const TempDirectory &) = delete;

    std::string path() const { return path_.string(); }
    std::string make(const std::string &name) const {
        std::filesystem::create_directories(path_ / name);
        return (path_ / name).string();
    }

  private:
    std::filesystem::path path_;
};

} // namespace mikrobi::test

#endif
