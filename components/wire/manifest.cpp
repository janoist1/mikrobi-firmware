#include "mikrobi/wire/manifest.hpp"

#include <algorithm>

#include "json.hpp"

namespace mikrobi::wire {
namespace {
constexpr Clock size_limit = 3670016;

bool opaque(const json::Value &value, Text &out) {
    out = value.string();
    return !out.empty() && out.size() <= 64 && std::all_of(out.begin(), out.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_';
    });
}
bool count(const json::Value &value, Clock least, Clock most, Count &out) {
    Clock number{};
    if (!value.integer(number) || number < least || number > most) {
        return false;
    }
    out = static_cast<Count>(number);
    return true;
}
bool digest(Text text, std::array<std::uint8_t, 32> &out) {
    if (text.size() != 2 * out.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto at = Text("0123456789abcdef").find(text[i]);
        if (at == Text::npos) {
            return false;
        }
        out[i / 2] = static_cast<std::uint8_t>(out[i / 2] * 16 + at);
    }
    return true;
}
} // namespace

bool ManifestReader::read(Text input, Manifest &out) noexcept {
    out = {};
    json::Value root;
    return json::parse(input, strings_.data(), keys_.data(), root) == Status::accept &&
           opaque(root.member("id"), out.id) && opaque(root.member("board"), out.board) &&
           opaque(root.member("layout"), out.layout) &&
           opaque(root.member("build_id"), out.build_id) &&
           opaque(root.member("bootloader"), out.bootloader) &&
           opaque(root.member("app"), out.app) && opaque(root.member("pack"), out.pack) &&
           opaque(root.member("store"), out.store) &&
           root.member("image_format").string() == "esp-app" &&
           root.member("range").raw == "false" &&
           count(root.member("size"), 1, size_limit, out.size) &&
           count(root.member("selection"), 0, UINT32_MAX, out.selection) &&
           digest(root.member("sha256").string(), out.digest);
}
} // namespace mikrobi::wire
