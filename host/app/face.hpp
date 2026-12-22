#ifndef MIKROBI_HOST_APP_FACE_HPP
#define MIKROBI_HOST_APP_FACE_HPP

#include <array>
#include <cstdint>
#include <string_view>

#include "mikrobi/hal/display.hpp"

namespace mikrobi::app {

enum class Expression : std::uint8_t {
    neutral,
    attention, // A press or wake was taken, the capture is not open yet.
    listening,
    thinking,
    buffering,
    speaking,
    sleeping,
    error,
};
const char *name(Expression expression) noexcept;

// What the robot needs from a renderer. Owner context only. FW-025 replaces the placeholder
// below with an adapter around components/ui/eyes behind this same interface.
class Face {
  public:
    virtual ~Face() = default;
    // The latest call wins. The caption is borrowed for the call and may be empty.
    virtual void show(Expression expression, std::string_view caption) noexcept = 0;
    // Bounded: at most one strip per call.
    virtual void poll() noexcept = 0;
    // Draw nothing more. Poll until it returns true, then the display port is unused.
    virtual bool close() noexcept = 0;
};

struct Geometry {
    std::uint16_t width{};
    std::uint16_t height{};
};

// Two blocks for eyes and a bar while a caption is set. Redraws the whole panel on a change.
class PlaceholderFace final : public Face {
  public:
    static constexpr std::uint16_t strip_rows = 16;
    // The slot must hold strip_rows full rows and stays loaned while a strip is presented.
    PlaceholderFace(hal::Display &display, Geometry panel, hal::BufferHandle slot,
                    std::uint16_t *pixels) noexcept
        : display_(display), panel_(panel), slot_(slot), pixels_(pixels) {}

    void show(Expression expression, std::string_view caption) noexcept override;
    void poll() noexcept override;
    bool close() noexcept override {
        closed_ = true;
        return !loaned_;
    }

  private:
    void draw() const noexcept;

    hal::Display &display_;
    const Geometry panel_;
    const hal::BufferHandle slot_;
    std::uint16_t *const pixels_;
    Expression expression_ = Expression::neutral;
    bool captioned_ = false;
    bool loaned_ = false;
    bool closed_ = false;
    std::uint16_t row_ = 0; // The next row to present, the panel height once it is complete.
    std::uint64_t sequence_ = 0;
};

} // namespace mikrobi::app

#endif
