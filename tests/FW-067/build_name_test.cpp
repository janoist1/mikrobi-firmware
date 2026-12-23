#include <doctest.h>

#include <string>

#include "mikrobi/app/build_name.hpp"

using mikrobi::app::BuildName;

TEST_CASE("the server gets the version and the hash of the build") {
    CHECK(std::string(BuildName("1.0.0-alpha.1", "0123456789abcdef").c_str()) ==
          "1_0_0-alpha_1-0123456789abcdef");
    CHECK(std::string(BuildName("1.0.0", "").c_str()) == "1_0_0");
}

TEST_CASE("no version can break the identifier of the hello") {
    const std::string name = BuildName("1.0+dirty \xc3\xa9", "zz/zz").c_str();
    CHECK(name == "1_0_dirty___-zz_zz");
    const std::string longest = BuildName(std::string(99, 'v'), std::string(99, 'h')).c_str();
    CHECK(longest == std::string(32, 'v') + "-" + std::string(16, 'h'));
    CHECK(longest.size() <= 64);
}
