#ifndef MIKROBI_HOST_APP_EVENTS_HPP
#define MIKROBI_HOST_APP_EVENTS_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace mikrobi::app {

// What the robot did, in order. Names are fixed literals and everything else is a number, so a
// log can never carry a transcript, a caption, an identifier or a credential.
struct Event {
    std::uint64_t at_us{};
    const char *name = "";
    std::uint32_t turn{};
    std::uint32_t stream{};
    std::int64_t value{};
};

class Observer {
  public:
    virtual ~Observer() = default;
    virtual void note(const Event &event) = 0;
};

class EventLog final : public Observer {
  public:
    void note(const Event &event) override { events.push_back(event); }
    std::vector<Event> events;
};

} // namespace mikrobi::app

#endif
