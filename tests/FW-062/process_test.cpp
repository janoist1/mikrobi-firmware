#include <doctest.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "support.hpp"
#include "synthetic_server.hpp"
#include "tls_peer.hpp"

// The command line robot as a child process, over TLS on loopback. This is how PR-017, SV-063 and
// FW-064 run it. Nothing here opens an audio device or a window.

using namespace mikrobi;
using namespace mikrobi::test;

namespace {
constexpr const char *credential = "synthetic-credential";
const Validity decades{"20200101000000", "20400101000000"};

std::uint64_t now_us() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

class Child {
  public:
    explicit Child(const std::vector<std::string> &arguments,
                   const std::string &binary = MIKROBI_SIM_BINARY) {
        std::array<int, 2> out{};
        REQUIRE(::pipe(out.data()) == 0);
        REQUIRE(::fcntl(out[0], F_SETFL, O_NONBLOCK) == 0);
        posix_spawn_file_actions_t actions{};
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, out[0]);
        std::string variable = std::string("SIM_BEARER=") + credential;
        std::vector<std::string> copies = arguments;
        copies.insert(copies.begin(), binary);
        std::vector<char *> argv(copies.size() + 1, nullptr);
        std::transform(copies.begin(), copies.end(), argv.begin(),
                       [](std::string &copy) { return &copy[0]; });
        // An interactive build must never reach a real device from a test.
        std::string audio = "SDL_AUDIODRIVER=dummy", video = "SDL_VIDEODRIVER=dummy";
        std::array<char *, 4> environment{variable.data(), audio.data(), video.data(), nullptr};
        const int failed = ::posix_spawn(&pid_, binary.c_str(), &actions, nullptr, argv.data(),
                                         environment.data());
        posix_spawn_file_actions_destroy(&actions);
        ::close(out[1]);
        output_ = out[0];
        REQUIRE(failed == 0);
    }
    ~Child() {
        if (!exit_) {
            ::kill(pid_, SIGKILL);
            ::waitpid(pid_, nullptr, 0);
        }
        ::close(output_);
    }
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;

    void interrupt() const { ::kill(pid_, SIGTERM); }
    bool running() {
        std::array<char, 4096> buffer{};
        for (auto size = ::read(output_, buffer.data(), buffer.size()); size > 0;
             size = ::read(output_, buffer.data(), buffer.size())) {
            text.append(buffer.data(), static_cast<std::size_t>(size));
        }
        int status = 0;
        if (!exit_ && ::waitpid(pid_, &status, WNOHANG) == pid_) {
            exit_ = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
            return true; // One more read for the last lines.
        }
        return !exit_;
    }
    int code() const { return exit_.value_or(-1000); }
    // The number after a report field.
    std::int64_t field(const std::string &name) const {
        const auto report = text.rfind("{\"type\":\"report\"");
        const auto at = report == std::string::npos ? report : text.find(name + "\":", report);
        return at == std::string::npos ? -1 : std::stoll(text.substr(at + name.size() + 2));
    }

    // The text after a report field, without quotes.
    std::string word(const std::string &name) const {
        const auto at = text.find("\"" + name + "\":\"", text.rfind("{\"type\":\"report\""));
        const auto start = at == std::string::npos ? at : at + name.size() + 4;
        return at == std::string::npos ? "" : text.substr(start, text.find('"', start) - start);
    }

    std::string text;

  private:
    pid_t pid_ = 0;
    int output_ = -1;
    std::optional<int> exit_;
};

struct Bench {
    explicit Bench(Plan plan = {}) : server(std::move(plan)) {}

    std::vector<std::string> arguments(const std::string &script, const TestPki &trusted) const {
        const auto der = trusted.authority_der();
        const auto ca = files.path() + "/ca.der";
        std::ofstream(ca, std::ios::binary)
            .write(reinterpret_cast<const char *>(der.data()),
                   static_cast<std::streamsize>(der.size()));
        const auto scenario = files.path() + "/scenario.txt";
        std::ofstream(scenario) << script;
        return {"--server",
                "localhost:" + std::to_string(peer.port()),
                "--ca",
                ca,
                "--credential-env",
                "SIM_BEARER",
                "--scenario",
                scenario,
                "--seed",
                "7"};
    }
    void step() {
        peer.step();
        if (peer.accepted() != connections) {
            connections = peer.accepted();
            server.disconnected();
            server.connected();
        }
        if (peer.established() && connections > 0) {
            server.receive(peer.received, now_us());
            peer.received.clear();
            server.step(now_us());
            peer.outgoing += server.output;
            server.output.clear();
        }
    }
    int run(Child &child, const std::function<void()> &act = {}, unsigned limit_ms = 20'000) {
        const auto end = now_us() + limit_ms * 1000ULL;
        while (child.running() && now_us() < end) {
            step();
            if (act) {
                act();
            }
            ::poll(nullptr, 0, 1);
        }
        return child.code();
    }

    TempDirectory files;
    TestPki pki{1, "localhost", decades, decades};
    TlsPeer peer{pki};
    SyntheticServer server;
    int connections = 0;
};

void little(std::string &out, std::uint32_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>((value >> (8U * i)) & 0xffU));
    }
}

// A 400 Hz square wave as a mono 16 kHz PCM16 file.
std::string tone_file(unsigned ms) {
    const std::uint32_t bytes = 32 * ms;
    std::string out = "RIFF";
    little(out, 36 + bytes, 4);
    out += "WAVEfmt ";
    little(out, 16, 4);
    little(out, 1, 2);
    little(out, 1, 2);
    little(out, 16000, 4);
    little(out, 32000, 4);
    little(out, 2, 2);
    little(out, 16, 2);
    out += "data";
    little(out, bytes, 4);
    for (unsigned i = 0; i < 16 * ms; ++i) {
        little(out, (i / 20) % 2 ? 9000U : 0x10000U - 9000U, 2);
    }
    return out;
}

// Every name that a program may read from standard output, as `name` in the lines of a run.
std::vector<std::string> names_in(const std::string &output) {
    std::vector<std::string> names;
    std::istringstream lines(output);
    for (std::string line; std::getline(lines, line);) {
        CHECK(line.rfind("{\"type\":\"", 0) == 0);
        CHECK(line.back() == '}');
        const bool event = line.rfind("{\"type\":\"event\"", 0) == 0;
        for (auto at = line.find('"'); at != std::string::npos; at = line.find('"', at + 1)) {
            const auto start = at + 1;
            at = line.find('"', start);
            const auto name = line.substr(start, at - start);
            const bool key = line[at + 1] == ':';
            if (event ? !key : key && name != "type") {
                names.push_back(name);
            }
        }
    }
    return names;
}

const std::string turns = "wait online\ntalk\nwait playing\nwait idle\nwake\nwait playing\n"
                          "wait idle\n";
} // namespace

TEST_CASE("the command line robot completes two turns over verified TLS") {
    Bench bench;
    Child child(bench.arguments(turns, bench.pki));
    REQUIRE(bench.run(child) == 0);
    CHECK(child.text.rfind("{\"type\":\"ready\",\"elapsed_us\":", 0) == 0);
    CHECK(child.text.substr(child.text.size() - 2) == "}\n");
    CHECK(child.field("turns_completed") == 2);
    CHECK(child.field("played_samples") == 24000);
    CHECK(child.field("scripted_wakes") == 1);
    CHECK(child.field("detector_wakes") == 0);
    CHECK(child.field("transport_aborts") == 0);
    CHECK(child.field("disconnects") == 0);
    CHECK(child.text.find(credential) == std::string::npos);
    CHECK(bench.server.violations == std::vector<std::string>{});
}

TEST_CASE("the command line robot speaks a clip and documents all that it prints") {
    Plan plan;
    plan.turns[0].endpoint_after = 0; // Push to talk: the robot ends the capture.
    Bench bench(plan);
    auto arguments = bench.arguments("wait online\ntalk hello\nwait listening\nsleep 700\nfinish\n"
                                     "wait playing\nwait idle\nwake\nfinish\n",
                                     bench.pki);
    const auto clip = bench.files.path() + "/hello.wav", secret = bench.files.path() + "/bearer";
    std::ofstream(clip, std::ios::binary) << tone_file(600);
    std::ofstream(secret) << credential << "\n";
    arguments[4] = "--credential-file";
    arguments[5] = secret;
    arguments.insert(arguments.end(), {"--clip", "hello=" + clip, "--address", "127.0.0.1",
                                       "--manual", "--no-resume", "--events"});
    Child child(arguments);
    REQUIRE(bench.run(child) == 0);
    CHECK(bench.server.trace.at(0) == "hello up=20 down=20 resume=none fresh");
    CHECK(bench.server.trace.at(1) == "listen_open button manual");
    CHECK(bench.server.upload_samples() >= 16 * 600);
    CHECK(bench.server.upload_peak() > 0.1);
    CHECK(bench.server.violations == std::vector<std::string>{});
    CHECK(child.field("turns_completed") == 1);
    CHECK(child.field("steps_ignored") == 1); // Finish, before the capture of the wake is open.
    const auto digest = child.word("played_digest");
    CHECK(digest.size() == 16);
    CHECK(digest.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(digest != "cbf29ce484222325"); // FNV-1a of nothing.

    Child help({"--help"});
    REQUIRE(bench.run(help) == 0);
    const auto names = names_in(child.text);
    CHECK(names.size() > 40);
    for (const auto &name : names) {
        CAPTURE(name);
        const bool eyes = name.rfind("eyes_", 0) == 0;
        CHECK(help.text.find(eyes ? name.substr(5) : name) != std::string::npos);
    }
}

TEST_CASE("a termination request says goodbye and still reports") {
    Plan plan;
    plan.turns[0].reply_samples = 480'000;
    Bench bench(plan);
    auto arguments = bench.arguments("wait online\ntalk\nwait playing\nsleep 60000\n", bench.pki);
    arguments.emplace_back("--events");
    Child child(arguments);
    bool sent = false;
    const int code = bench.run(child, [&] {
        if (!sent && child.text.find("\"name\":\"play\"") != std::string::npos) {
            sent = true;
            child.interrupt();
        }
    });
    CHECK(code == 0);
    CHECK(child.field("sessions") == 1);
    CHECK(child.field("cancels") == 1);
    CHECK(child.field("played_samples") > 0);
    const auto &trace = bench.server.trace;
    CHECK(std::find(trace.begin(), trace.end(), "goodbye shutdown") != trace.end());
}

TEST_CASE("an unknown authority never sees the credential and the run ends") {
    Bench bench;
    const TestPki other{2, "localhost", decades, decades};
    Child child(bench.arguments("wait online 1500\n", other));
    const int code = bench.run(child);
    CHECK(code == 4);
    CHECK(child.field("sessions") == 0);
    CHECK(bench.server.trace.empty());
    CHECK(child.text.find("\"ready\"") == std::string::npos);
}

TEST_CASE("a rejected credential exits with the denied code") {
    Plan plan;
    plan.greeting = Plan::Greeting::no_upgrade;
    Bench bench(plan);
    Child child(bench.arguments("wait online 5000\n", bench.pki));
    CHECK(bench.run(child) == 4);
}

TEST_CASE("a server that never answers ends in a timeout, not in a hang") {
    Bench bench;
    bench.peer.silent = true;
    auto arguments = bench.arguments("wait online\n", bench.pki);
    arguments.insert(arguments.end(), {"--time-limit-ms", "700"});
    Child child(arguments);
    CHECK(bench.run(child, {}, 8000) == 5);
    CHECK(child.field("exit_code") == 5);
}

TEST_CASE("usage and setup mistakes have their own codes and repeat no values") {
    Bench bench;
    const auto good = bench.arguments("wait online\n", bench.pki);
    const auto run = [&bench](const std::vector<std::string> &arguments) {
        Child child(arguments);
        const int code = bench.run(child, {}, 5000);
        CHECK(child.text.find("secret") == std::string::npos);
        return code;
    };
    CHECK(run({}) == 2);
    CHECK(run({"--credential", "secret"}) == 2);
    CHECK(run({"--help"}) == 0);
    auto missing = good;
    missing[5] = "secret_NOT_SET";
    CHECK(run(missing) == 3);
    auto interactive = good;
    interactive.emplace_back("--microphone");
    CHECK(run(interactive) == 3); // This build has no devices, so nothing can open.
    auto remote = good;
    remote[1] = "secret.example:443";
    CHECK(run(remote) == 2);
    auto elsewhere = good;
    elsewhere.insert(elsewhere.end(), {"--address", "192.0.2.1"});
    CHECK(run(elsewhere) == 2);
}

#ifdef MIKROBI_SIM_SDL_BINARY
// Built with MIKROBI_HOST_SDL only, so not part of the required inventory of the default presets.
TEST_CASE("the interactive robot completes two turns on dummy devices") {
    Bench bench;
    auto arguments = bench.arguments(turns, bench.pki);
    arguments.insert(arguments.end(), {"--window", "--speaker", "--microphone"});
    Child child(arguments, MIKROBI_SIM_SDL_BINARY);
    REQUIRE(bench.run(child) == 0);
    CHECK(child.text.find("keys: space talk") != std::string::npos);
    CHECK(child.field("turns_completed") == 2);
    CHECK(child.field("played_samples") == 24000);
    CHECK(child.field("transport_aborts") == 0);
    CHECK(bench.server.violations == std::vector<std::string>{});
}
#endif
