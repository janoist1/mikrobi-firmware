#ifndef MIKROBI_APP_MOOD_HPP
#define MIKROBI_APP_MOOD_HPP

#include "mikrobi/app/face.hpp"
#include "mikrobi/app/link.hpp"

namespace mikrobi::app {

// Which expression the state of the session calls for.
class Mood {
  public:
    // Once per pass of the owner.
    Expression read(const Link &link, std::uint64_t now_us) noexcept;

  private:
    std::uint32_t lost_seen_ = 0;
    std::uint64_t lost_until_us_ = 0;
};

} // namespace mikrobi::app

#endif
