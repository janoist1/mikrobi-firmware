#include "mikrobi/update/http_get.hpp"

#include <algorithm>
#include <cstring>

#include "mikrobi/contract/contract.hpp"

namespace mikrobi::update {

using hal::Status;

namespace {
constexpr std::uint64_t close_us = 100'000;

bool visible(std::string_view text) noexcept {
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](char c) { return c > ' ' && c < 127; });
}
char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool equal(std::string_view text, std::string_view expected) noexcept {
    return text.size() == expected.size() &&
           std::equal(text.begin(), text.end(), expected.begin(),
                      [](char left, char right) { return lower(left) == right; });
}
std::string_view trim(std::string_view text) noexcept {
    const auto from = text.find_first_not_of(" \t");
    return from == std::string_view::npos
               ? std::string_view{}
               : text.substr(from, text.find_last_not_of(" \t") - from + 1);
}
bool number(std::string_view text, std::uint32_t &out) noexcept {
    if (text.empty() || text.size() > 9) {
        return false;
    }
    out = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        out = out * 10 + static_cast<unsigned>(c - '0');
    }
    return true;
}
} // namespace

bool parse_head(std::string_view head, Fetch::Reply &reply) noexcept {
    reply = {};
    auto end = head.find("\r\n");
    const auto line = head.substr(0, end);
    std::uint32_t code = 0;
    if (line.substr(0, 9) != "HTTP/1.1 " || line.size() < 12 ||
        (line.size() > 12 && line[12] != ' ') || !number(line.substr(9, 3), code)) {
        return false;
    }
    reply.code = code;
    bool plain = true, sized = false;
    head.remove_prefix(end + 2);
    while ((end = head.find("\r\n")) != 0 && end != std::string_view::npos) {
        const auto field = head.substr(0, end);
        head.remove_prefix(end + 2);
        const auto colon = field.find(':');
        if (colon == std::string_view::npos) {
            return false;
        }
        const auto name = field.substr(0, colon);
        const auto value = trim(field.substr(colon + 1));
        if (equal(name, "content-length")) {
            plain = plain && !sized && number(value, reply.length);
            sized = true;
        } else if (equal(name, "transfer-encoding") ||
                   (equal(name, "content-encoding") && !equal(value, "identity"))) {
            plain = false;
        } else if (equal(name, "content-type")) {
            const auto type = trim(value.substr(0, value.find(';')));
            reply.type = equal(type, "application/json")           ? Fetch::Type::json
                         : equal(type, "application/octet-stream") ? Fetch::Type::binary
                                                                   : Fetch::Type::other;
        } else if (equal(name, "retry-after")) { // A date does not count.
            std::uint32_t seconds = 0;
            reply.retry_s = number(value, seconds) ? std::min(seconds, 86'400U) : reply.retry_s;
        }
    }
    return plain && (sized || code == 204);
}

HttpGet::HttpGet(hal::Network &network, const hal::MonotonicClock &clock,
                 const hal::TlsEndpoint &endpoint, std::string_view bearer, Slot send,
                 Slot receive) noexcept
    : network_(network), clock_(clock), endpoint_(endpoint), bearer_(bearer), send_(send),
      receive_(receive) {
    MIKROBI_REQUIRE(send.data != nullptr && send.buffer.bytes >= request_bytes);
    MIKROBI_REQUIRE(receive.data != nullptr && receive.buffer.bytes > 0);
}

void HttpGet::open(std::string_view path, const Limits &limits) noexcept {
    hang_up();
    reply_ = {};
    head_size_ = sent_ = size_ = from_ = to_ = 0;
    left_ = 0;
    limits_ = limits;
    due_us_ = clock_.now().us + limits.total_us;
    waiting_ = visible(path) && path.size() <= path_.size();
    part_ = waiting_ ? Part::connecting : Part::broken;
    path_size_ = waiting_ ? path.copy(path_.data(), path_.size()) : 0;
}

void HttpGet::close() noexcept {
    waiting_ = false;
    hang_up();
}

// Whatever comes back later belongs to an older generation.
void HttpGet::hang_up() noexcept {
    if (!live_) {
        return;
    }
    live_ = false;
    const hal::Generation through{generation_};
    network_.cancel(through);
    const hal::Request last{{{generation_ + 1}, 1}, {{clock_.now().us + close_us}}};
    fence_ = {true};
    const auto status =
        network_.abort(last, through, {this, [](void *self, const hal::Completion &) noexcept {
                                           static_cast<HttpGet *>(self)->fence_.busy = false;
                                       }});
    if (status != Status::ok) {
        fence_.busy = false;
    }
}

hal::Request HttpGet::request(std::uint64_t limit_us) noexcept {
    return {{{generation_}, ++sequence_}, {{std::min(due_us_, clock_.now().us + limit_us)}}};
}

hal::Receiver<hal::BufferCompletion> HttpGet::transfer() noexcept {
    work_ = {true};
    return {this, [](void *self, const hal::BufferCompletion &event) noexcept {
                static_cast<HttpGet *>(self)->work_ = {false, true, event.result.status,
                                                       event.bytes};
            }};
}

void HttpGet::connect() noexcept {
    waiting_ = false;
    size_ = write_request();
    if (size_ == 0) {
        part_ = Part::broken;
        return;
    }
    generation_ += generation_ == 0 ? 1 : 2; // The one between belongs to the end of the last one.
    sequence_ = 0;
    live_ = true;
    work_ = {true};
    const auto status = network_.connect(
        request(connect_us), endpoint_,
        {this, [](void *self, const hal::ConnectResult &event) noexcept {
             static_cast<HttpGet *>(self)->work_ = {false, true, event.result.status, 0};
         }});
    if (status != Status::ok) {
        work_ = {false, true, status, 0};
    }
}

std::size_t HttpGet::write_request() noexcept {
    const std::string_view host(endpoint_.host.data());
    std::array<char, 6> port{};
    std::size_t digits = port.size();
    for (unsigned rest = endpoint_.port; rest != 0; rest /= 10) {
        port[--digits] = static_cast<char>('0' + rest % 10);
    }
    if (endpoint_.port != 443) {
        port[--digits] = ':';
    } else {
        digits = port.size();
    }
    const std::string_view pieces[] = {"GET ",
                                       {path_.data(), path_size_},
                                       " HTTP/1.1\r\nHost: ",
                                       host,
                                       {port.data() + digits, port.size() - digits},
                                       "\r\nConnection: close\r\nAccept-Encoding: identity\r\n"
                                       "Authorization: Bearer ",
                                       bearer_,
                                       "\r\n\r\n"};
    if (!visible(host) || !visible(bearer_)) {
        return 0;
    }
    std::size_t size = 0;
    for (const auto piece : pieces) {
        if (piece.size() > request_bytes - size) {
            return 0;
        }
        std::memcpy(send_.data + size, piece.data(), piece.size());
        size += piece.size();
    }
    return size;
}

void HttpGet::send() noexcept {
    std::memmove(send_.data, send_.data + sent_, size_ - sent_);
    size_ -= sent_;
    sent_ = 0;
    const auto status = network_.send(
        request(stall_us), {send_.buffer.handle, static_cast<std::uint32_t>(size_)}, transfer());
    if (status != Status::ok) {
        work_ = {false, true, status, 0};
    }
}

void HttpGet::receive() noexcept {
    from_ = to_ = 0;
    const auto status = network_.receive(request(stall_us), receive_.buffer, transfer());
    if (status != Status::ok) {
        work_ = {false, true, status, 0};
    }
}

void HttpGet::take_head() noexcept {
    const auto had = head_size_;
    const auto space = std::min(to_ - from_, head_.size() - had);
    std::memcpy(head_.data() + had, receive_.data + from_, space);
    head_size_ += space;
    const std::string_view head(head_.data(), head_size_);
    const auto end = head.find("\r\n\r\n");
    if (end == std::string_view::npos) {
        part_ = head_size_ == head_.size() ? Part::broken : Part::head;
        from_ = to_;
        return;
    }
    from_ += end + 4 - had;
    if (!parse_head(head.substr(0, end + 4), reply_) || reply_.length > limits_.bytes) {
        part_ = Part::broken;
        return;
    }
    left_ = reply_.code == 204 ? 0 : reply_.length;
    part_ = left_ == 0 ? Part::done : Part::body;
}

void HttpGet::advance() noexcept {
    if (work_.done) {
        work_.done = false;
        if (work_.status != Status::ok) {
            part_ = Part::broken; // Also an end of the connection before the end of the body.
        } else if (part_ == Part::connecting) {
            part_ = Part::sending;
        } else if (part_ == Part::sending) {
            sent_ = work_.bytes;
            part_ = sent_ == size_ ? Part::head : Part::sending;
        } else {
            from_ = 0;
            to_ = work_.bytes;
            if (part_ == Part::head) {
                take_head();
            }
        }
    }
    if (part_ != Part::done && clock_.now().us >= due_us_) {
        part_ = Part::broken;
    }
    if (part_ == Part::broken) {
        hang_up();
    } else if (!work_.busy && part_ == Part::sending) {
        send();
    } else if (!work_.busy && from_ == to_ && (part_ == Part::head || part_ == Part::body)) {
        receive();
    }
}

Fetch::Got HttpGet::give(std::uint8_t *output, std::size_t capacity) noexcept {
    if (part_ == Part::done || part_ == Part::broken) {
        return {part_ == Part::done ? Step::end : Step::failed, 0};
    }
    if (part_ != Part::body || work_.busy || from_ == to_ || capacity == 0) {
        return {Step::wait, 0};
    }
    // The server closes after the body, so what is behind it does not matter.
    const auto size = std::min({to_ - from_, capacity, std::size_t{left_}});
    std::memcpy(output, receive_.data + from_, size);
    from_ += size;
    left_ -= static_cast<std::uint32_t>(size);
    if (left_ == 0) {
        part_ = Part::done;
    }
    return {Step::data, size};
}

Fetch::Got HttpGet::poll(std::uint8_t *output, std::size_t capacity) noexcept {
    network_.poll();
    if (waiting_ && !draining()) {
        connect();
    }
    if (live_) {
        advance();
    }
    return give(output, capacity);
}

} // namespace mikrobi::update
