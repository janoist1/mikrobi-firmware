#ifndef MIKROBI_CONTRACT_CONTRACT_HPP
#define MIKROBI_CONTRACT_CONTRACT_HPP

#include <cstdlib>

namespace mikrobi::contract {

enum class Kind { precondition, postcondition, invariant };

struct Violation {
    Kind kind;
    const char *expression;
    const char *file;
    int line;
};

using Handler = void (*)(const Violation &) noexcept;

// Install a handler only while contract checks are quiescent. A null handler restores abort.
// Reporting can occur in any checking context. A returning handler is for tests that explicitly
// stop the invalid operation. Production callers must assume failure terminates execution.
namespace detail {

[[noreturn]] inline void abort_handler(const Violation &) noexcept { std::abort(); }

inline Handler handler = abort_handler;

inline void report(const Violation &violation) noexcept { handler(violation); }

} // namespace detail

inline Handler set_handler(Handler replacement) noexcept {
    const auto previous = detail::handler;
    detail::handler = replacement == nullptr ? detail::abort_handler : replacement;
    return previous;
}

} // namespace mikrobi::contract

// The unreachable statement still type-checks in release. Keep checks free of side effects.
#if !defined(NDEBUG) || defined(MIKROBI_SANITIZED)
#define MIKROBI_CHECK_CONTRACT(kind, ...)                                                          \
    do {                                                                                           \
        if (!static_cast<bool>((__VA_ARGS__))) {                                                   \
            ::mikrobi::contract::detail::report(                                                   \
                {::mikrobi::contract::Kind::kind, #__VA_ARGS__, __FILE__, __LINE__});              \
        }                                                                                          \
    } while (false)
#else
#define MIKROBI_CHECK_CONTRACT(kind, ...)                                                          \
    do {                                                                                           \
        if (false) {                                                                               \
            static_cast<void>(static_cast<bool>((__VA_ARGS__)));                                   \
        }                                                                                          \
    } while (false)
#endif

#define MIKROBI_REQUIRE(...) MIKROBI_CHECK_CONTRACT(precondition, __VA_ARGS__)
#define MIKROBI_ENSURE(...) MIKROBI_CHECK_CONTRACT(postcondition, __VA_ARGS__)
#define MIKROBI_INVARIANT(...) MIKROBI_CHECK_CONTRACT(invariant, __VA_ARGS__)

#endif
