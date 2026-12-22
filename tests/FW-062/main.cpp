#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>

#include <cstdio>
#include <cstdlib>

#include "mikrobi/contract/contract.hpp"

// A violated contract names itself before the process ends.
int main(int argc, char **argv) {
    mikrobi::contract::set_handler([](const mikrobi::contract::Violation &violation) noexcept {
        std::fprintf(stderr, "%s:%d: contract %s\n", violation.file, violation.line,
                     violation.expression);
        std::abort();
    });
    return doctest::Context(argc, argv).run();
}
