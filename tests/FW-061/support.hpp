#ifndef MIKROBI_TESTS_FW061_SUPPORT_HPP
#define MIKROBI_TESTS_FW061_SUPPORT_HPP

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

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
