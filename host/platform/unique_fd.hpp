#ifndef MIKROBI_HOST_PLATFORM_UNIQUE_FD_HPP
#define MIKROBI_HOST_PLATFORM_UNIQUE_FD_HPP

#include <unistd.h>

#include <utility>

namespace mikrobi::host {

// Owns one descriptor. Negative means empty.
class UniqueFd {
  public:
    explicit UniqueFd(int fd = -1) noexcept : fd_(fd) {}
    UniqueFd(UniqueFd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    UniqueFd &operator=(UniqueFd &&other) noexcept {
        if (this != &other) {
            reset(std::exchange(other.fd_, -1));
        }
        return *this;
    }
    ~UniqueFd() { reset(); }

    int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }
    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_;
};

} // namespace mikrobi::host

#endif
