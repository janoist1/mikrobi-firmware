#ifndef MIKROBI_APP_BUILD_NAME_HPP
#define MIKROBI_APP_BUILD_NAME_HPP

#include <array>
#include <cstddef>
#include <string_view>

namespace mikrobi::app {

// The `build` of the hello: the version of the firmware, then the start of the hash of its ELF.
// Protocol v1 has no dots in an identifier, so 1.0.0-alpha.1 is sent as 1_0_0-alpha_1. Anything
// else that is not allowed becomes an underscore too, because a refused hello would keep the robot
// offline.
class BuildName {
  public:
    BuildName(std::string_view version, std::string_view hash) noexcept {
        add(version.substr(0, version_limit));
        if (!hash.empty()) {
            add("-");
            add(hash.substr(0, hash_limit));
        }
    }
    const char *c_str() const noexcept { return text_.data(); }

  private:
    static constexpr std::size_t version_limit = 32;
    static constexpr std::size_t hash_limit = 16;

    static bool allowed(char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-';
    }
    void add(std::string_view part) noexcept {
        for (const char c : part) {
            text_[size_++] = allowed(c) ? c : '_';
        }
    }

    std::array<char, version_limit + 1 + hash_limit + 1> text_{};
    std::size_t size_ = 0;
};

} // namespace mikrobi::app

#endif
