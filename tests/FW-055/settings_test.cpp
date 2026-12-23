#include <doctest.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "mikrobi/migrate/wifi_settings.hpp"

using mikrobi::hal::Status;
using mikrobi::migrate::read_wifi;

namespace {

// Synthetic settings. The port has no way to write, so nothing else needs a check.
struct Store final : mikrobi::migrate::TextSource {
    std::map<std::string, std::string> text;
    std::map<std::string, Status> broken;
    std::vector<std::string> asked;

    Status read(const char *key, char *output, std::size_t capacity) noexcept override {
        asked.emplace_back(key);
        if (const auto found = broken.find(key); found != broken.end()) {
            return found->second;
        }
        const auto found = text.find(key);
        if (found == text.end()) {
            return Status::not_found;
        }
        if (found->second.size() >= capacity) {
            return Status::corrupt;
        }
        std::memcpy(output, found->second.c_str(), found->second.size() + 1);
        return Status::ok;
    }
};

} // namespace

TEST_CASE("saved networks arrive in order, also past a gap") {
    Store store;
    store.text = {{"ssid", "one"},
                  {"password", "synthetic-1"},
                  {"ssid2", std::string(32, 'n')},
                  {"password2", ""},
                  {"ssid9", "ten"},
                  {"password9", std::string(64, 'a')}};
    mikrobi::link::Networks networks;
    const auto result = read_wifi(store, networks);
    CHECK(result.status == Status::ok);
    CHECK(result.skipped == 0);
    REQUIRE(networks.size == 3);
    CHECK(std::string(networks.items[0].ssid.data()) == "one");
    CHECK(std::string(networks.items[0].password.data()) == "synthetic-1");
    CHECK(std::string(networks.items[1].ssid.data()) == std::string(32, 'n'));
    CHECK(std::string(networks.items[1].password.data()).empty());
    CHECK(std::string(networks.items[2].password.data()) == std::string(64, 'a'));
    CHECK(std::count(store.asked.begin(), store.asked.end(), "ssid1") == 1);
    CHECK(std::count(store.asked.begin(), store.asked.end(), "ssid10") == 0);
}

TEST_CASE("entries that cannot work are counted and left out") {
    Store store;
    const std::vector<std::string> passwords{"short77", std::string(64, 'x'), std::string(65, 'a'),
                                             "12345678", std::string(63, 'x')};
    for (std::size_t i = 0; i < passwords.size(); ++i) {
        const auto suffix = i == 0 ? "" : std::to_string(i);
        store.text["ssid" + suffix] = "net" + suffix;
        store.text["password" + suffix] = passwords[i];
    }
    store.text["ssid5"] = "no password entry";
    store.text["ssid6"] = ""; // Without a name.
    store.text["password6"] = "synthetic-6";
    store.text["ssid7"] = std::string(33, 'n');
    store.text["password8"] = "no name entry";
    mikrobi::link::Networks networks;
    const auto result = read_wifi(store, networks);
    CHECK(result.status == Status::ok);
    CHECK(result.skipped == 6);
    REQUIRE(networks.size == 2);
    CHECK(std::string(networks.items[0].ssid.data()) == "net3");
    CHECK(std::string(networks.items[1].ssid.data()) == "net4");
}

TEST_CASE("an empty store and a failing store are told apart") {
    Store store;
    mikrobi::link::Networks networks;
    CHECK(read_wifi(store, networks).status == Status::not_found);
    store.text = {{"ssid", "one"}, {"password", "synthetic-1"}, {"ssid1", "two"}};
    for (const auto *key : {"ssid3", "password1"}) {
        store.broken = {{key, Status::io_error}};
        CHECK(read_wifi(store, networks).status == Status::io_error);
        CHECK(networks.size == 0);
        CHECK(networks.items[0].password[0] == '\0'); // Nothing half read stays behind.
    }
}
