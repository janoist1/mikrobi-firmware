#include <doctest.h>

#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>

#include "identity.hpp"
#include "storage_fixture.hpp"

namespace fs = std::filesystem;
using mikrobi::hal::Status;
using mikrobi::host::RobotRoot;
using namespace mikrobi::test;

namespace {

// Point HOME and the working directory at decoys for one test.
class DecoyHome {
  public:
    explicit DecoyHome(const std::string &path) : previous_directory_(fs::current_path()) {
        const auto *home = std::getenv("HOME");
        had_home_ = home != nullptr;
        previous_home_ = had_home_ ? home : "";
        ::setenv("HOME", path.c_str(), 1);
        fs::current_path(path);
    }
    ~DecoyHome() {
        fs::current_path(previous_directory_);
        had_home_ ? ::setenv("HOME", previous_home_.c_str(), 1) : ::unsetenv("HOME");
    }
    DecoyHome(const DecoyHome &) = delete;
    DecoyHome &operator=(const DecoyHome &) = delete;

  private:
    fs::path previous_directory_;
    std::string previous_home_;
    bool had_home_ = false;
};

void write_file(const std::string &path, const std::string &value) {
    std::ofstream(path, std::ios::binary) << value;
}

std::string read_file(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

} // namespace

TEST_CASE("restarted devices read only their own settings and keep their identity") {
    const TempDirectory temp;
    const std::string roots[] = {temp.make("robot-a"), temp.make("robot-b")};
    mikrobi::host::IdentityVault vault;
    const mikrobi::host::IdentityHandle identities[] = {vault.add("synthetic-credential-a"),
                                                        vault.add("synthetic-credential-b")};
    {
        Device a(roots[0]);
        Device b(roots[1]);
        CHECK(a.write(7, "alpha") == Status::ok);
        CHECK(b.write(7, "beta") == Status::ok);
        CHECK(a.write(8, "only a") == Status::ok);
    }
    Device a(roots[0]);
    Device b(roots[1]);
    CHECK(a.read(7) == "alpha");
    CHECK(b.read(7) == "beta");
    CHECK(a.read(8) == "only a");
    CHECK(b.read(8) == "<not_found>");

    // A handle works only in the vault that issued it.
    const auto first_of_new_vault = [](const std::string &credential) {
        return mikrobi::host::IdentityVault().add(credential);
    };
    mikrobi::host::IdentityVault other;
    const auto foreign = other.add("synthetic-credential-c");
    CHECK_FALSE(foreign == identities[0]);
    CHECK(vault.credential(foreign) == nullptr);
    CHECK(other.credential(identities[0]) == nullptr);
    CHECK(vault.credential(first_of_new_vault("gone")) == nullptr);
    CHECK_FALSE(first_of_new_vault("gone") == first_of_new_vault("gone"));

    // The identity comes from the composition and never reaches the settings files.
    CHECK(*vault.credential(identities[0]) == "synthetic-credential-a");
    CHECK(*vault.credential(identities[1]) == "synthetic-credential-b");
    CHECK_FALSE(identities[0] == identities[1]);
    CHECK(vault.credential({}) == nullptr);
    for (const auto &entry : fs::recursive_directory_iterator(temp.path())) {
        if (entry.is_regular_file()) {
            CHECK(read_file(entry.path()).find("synthetic-credential") == std::string::npos);
        }
    }
}

TEST_CASE("robot roots refuse home directories, links and traversal") {
    const TempDirectory temp;
    const auto robot = temp.make("robots/one");
    const auto home = temp.make("users/me");
    const auto inside_home = temp.make("users/me/robot");
    REQUIRE(::symlink(robot.c_str(), (temp.path() + "/link").c_str()) == 0);
    REQUIRE(::symlink((temp.path() + "/robots").c_str(), (temp.path() + "/parent").c_str()) == 0);
    write_file(temp.path() + "/file", "x");

    const DecoyHome decoy(home);
    CHECK_FALSE(RobotRoot::open(::getpwuid(::getuid())->pw_dir)); // Whatever HOME says.
    const std::string refused[] = {
        "",
        "/",
        "robots/one",
        home,
        inside_home,
        temp.path(), // Contains the home.
        temp.path() + "/users",
        temp.path() + "/link",
        temp.path() + "/parent/one",
        temp.path() + "/robots/../robots/one",
        temp.path() + "/robots/./one",
        temp.path() + "//robots/one",
        robot + "/",
        temp.path() + "/file",
        temp.path() + "/absent",
        robot + std::string("\0/x", 3),
    };
    for (const auto &path : refused) {
        CAPTURE(path);
        CHECK_FALSE(RobotRoot::open(path));
    }
    const auto held = RobotRoot::open(robot);
    CHECK(held);
    CHECK_FALSE(RobotRoot::open(robot)); // One robot per root.
}

TEST_CASE("an unresolvable home refuses every root") {
    const TempDirectory temp;
    const auto robot = temp.make("robot");
    const auto loop = temp.path() + "/loop";
    REQUIRE(::symlink(loop.c_str(), loop.c_str()) == 0);
    const DecoyHome decoy(temp.make("home"));
    ::setenv("HOME", loop.c_str(), 1);
    CHECK_FALSE(RobotRoot::open(robot));
    ::setenv("HOME", (temp.path() + "/absent").c_str(), 1);
    CHECK(RobotRoot::open(robot)); // Nothing there to protect.
}

TEST_CASE("file helpers accept a single name inside the root") {
    const TempDirectory temp;
    write_file(temp.path() + "/outside", "decoy");
    const auto root = RobotRoot::open(temp.make("robot"));
    temp.make("robot/inner");
    write_file(temp.path() + "/robot/inner/file", "x");
    REQUIRE(root);
    std::uint8_t data[8] = {'n', 'e', 'w'};
    const auto absolute = temp.path() + "/outside";
    for (const char *name : {"", ".", "..", "../outside", "inner/file", "inner/", "pending.tmp",
                             absolute.c_str(), static_cast<const char *>(nullptr)}) {
        CAPTURE((name != nullptr ? name : "null"));
        std::uint32_t bytes = 1;
        mikrobi::host::UniqueFd file;
        CHECK(root->read(name, data, sizeof(data), bytes) == Status::invalid);
        CHECK(bytes == 0);
        CHECK(root->open_file(name, 0, file) == Status::invalid);
        CHECK(root->replace(name, data, 3, {}).status == Status::invalid);
    }
    // A refused file is not handed out either.
    REQUIRE(::link(absolute.c_str(), (temp.path() + "/robot/linked").c_str()) == 0);
    mikrobi::host::UniqueFd refused;
    CHECK(root->open_file("linked", 0, refused) == Status::corrupt);
    CHECK_FALSE(refused);
    CHECK(read_file(absolute) == "decoy");
    CHECK(root->replace("plain", data, 3, {}).status == Status::ok);
}

TEST_CASE("storage reads nothing outside its root") {
    const TempDirectory temp;
    const auto root = temp.make("robot");
    const auto home = temp.make("home");
    const std::string record = "/record-00000007";
    write_file(home + record, "decoy");
    write_file(home + "/flash", "decoy");
    const DecoyHome decoy(home);

    Device device(root);
    REQUIRE(device.storage);
    CHECK(device.read(7) == "<not_found>");

    SUBCASE("symlink") {
        REQUIRE(::symlink((home + record).c_str(), (root + record).c_str()) == 0);
    }
    SUBCASE("hard link") { REQUIRE(::link((home + record).c_str(), (root + record).c_str()) == 0); }
    SUBCASE("fifo") { REQUIRE(::mkfifo((root + record).c_str(), 0600) == 0); }
    SUBCASE("directory") { fs::create_directory(root + record); }
    CHECK(device.read(7) == "<corrupt>");
    // Nor does a write touch the planted name, because it could not be brought back.
    CHECK(device.write(7, "own") == Status::corrupt);
    CHECK(device.read(7) == "<corrupt>");
    CHECK(read_file(home + record) == "decoy");
}

TEST_CASE("a planted flash link is refused and a moved root stays bound") {
    const TempDirectory temp;
    const auto root = temp.make("robot");
    write_file(temp.path() + "/outside", std::string(Device::flash_bytes, 'x'));
    REQUIRE(::symlink((temp.path() + "/outside").c_str(), (root + "/flash").c_str()) == 0);
    CHECK_FALSE(Device(root).storage);
    fs::remove(root + "/flash");

    Device device(root);
    REQUIRE(device.write(7, "mine") == Status::ok);
    fs::rename(root, temp.path() + "/moved");
    const auto other = temp.make("robot"); // Same path, different directory.
    write_file(other + "/record-00000007", "swapped");
    CHECK(device.read(7) == "mine");
}
