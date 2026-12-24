#ifndef MIKROBI_UPDATE_FETCH_HPP
#define MIKROBI_UPDATE_FETCH_HPP

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mikrobi::update {

// One GET at a time from the server of this robot, with its own identity. Nothing here blocks.
class Fetch {
  public:
    enum class Step : std::uint8_t { wait, data, end, failed };
    struct Got {
        Step step{};
        std::size_t bytes{}; // With `data`.
    };
    struct Limits {
        std::uint64_t total_us{}; // For everything, from here on.
        std::uint32_t bytes{};    // A longer body fails.
    };
    enum class Type : std::uint8_t { other, json, binary };
    struct Reply { // Known from the first `data` or `end` on, and after `failed` if it came so far.
        unsigned code{};
        std::uint32_t length{}; // As declared.
        Type type{};
        std::uint32_t retry_s{}; // The server asks for so much patience.
    };

    virtual ~Fetch() = default;
    // Ends the one before. The path is copied.
    virtual void open(std::string_view path, const Limits &limits) noexcept = 0;
    // `end` and `failed` stay until the next `open`. After `close` this only has to be called until
    // `closed`.
    virtual Got poll(std::uint8_t *output, std::size_t capacity) noexcept = 0;
    virtual const Reply &reply() const noexcept = 0;
    virtual void close() noexcept = 0;
    virtual bool closed() const noexcept = 0;
};

} // namespace mikrobi::update

#endif
