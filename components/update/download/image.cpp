#include "mikrobi/update/image.hpp"

#include <algorithm>
#include <string_view>

namespace mikrobi::update {

namespace {
using namespace std::string_view_literals;
// Of the SDK: esp_image_header_t and esp_app_desc_t.
constexpr std::uint8_t image_magic = 0xE9;
constexpr std::size_t chip = 12, description = 32;
constexpr std::uint8_t esp32s3 = 9;
constexpr auto description_magic = "\x32\x54\xCD\xAB"sv;
constexpr std::size_t project = description + 48, elf = description + 144;
constexpr auto own_project = "mikrobi_firmware\0"sv; // The name in the top CMakeLists.txt.
} // namespace

ImageHead read_head(const std::uint8_t *data) noexcept {
    ImageHead head;
    if (data[0] != image_magic) {
        return head;
    }
    const auto holds = [data](std::size_t at, std::string_view text) {
        return std::equal(text.begin(), text.end(), data + at, [](char expected, std::uint8_t is) {
            return static_cast<std::uint8_t>(expected) == is;
        });
    };
    head.kind = data[chip] == esp32s3 && data[chip + 1] == 0 &&
                        holds(description, description_magic) && holds(project, own_project)
                    ? Kind::own
                    : Kind::foreign;
    std::copy_n(data + elf, head.app.size(), head.app.begin());
    return head;
}

} // namespace mikrobi::update
