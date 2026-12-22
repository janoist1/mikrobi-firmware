#ifndef MIKROBI_HOST_APP_CONSOLE_HPP
#define MIKROBI_HOST_APP_CONSOLE_HPP

#include <memory>

#include "options.hpp"
#include "robot.hpp"

namespace mikrobi::app {

// The interactive devices. A headless build links a version that has none, so the program itself
// never mentions SDL. Everything runs on the main thread, which also owns the robot.
class Console {
  public:
    virtual ~Console() = default;
    // Open exactly the devices that the options name. The microphone needs its own flag.
    virtual bool open(const Options &options) = 0;
    // Null for a device that was not requested.
    virtual audio::Input *input() noexcept = 0;
    virtual audio::Output *output() noexcept = 0;
    virtual Face *face() noexcept = 0;
    // Deliver keys and window events to the robot. Call once per pass.
    virtual void step(Robot &robot) noexcept = 0;
    // Pump after the robot has closed. True once every device callback has returned.
    virtual bool close() noexcept = 0;
};

// Null if this build has no interactive devices.
std::unique_ptr<Console> make_console(const hal::MonotonicClock &clock);

} // namespace mikrobi::app

#endif
