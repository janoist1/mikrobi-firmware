#include "scenario.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <sstream>
#include <utility>

namespace mikrobi::app {
namespace {
using Words = std::vector<std::string>;
constexpr std::uint64_t default_wait_ms = 60'000;
constexpr std::uint64_t longest_ms = 3'600'000;

template <class Value, std::size_t N>
std::optional<Value> lookup(const std::array<std::pair<const char *, Value>, N> &names,
                            const std::string &word) {
    const auto found = std::find_if(names.begin(), names.end(),
                                    [&word](const auto &entry) { return word == entry.first; });
    return found == names.end() ? std::nullopt : std::optional<Value>(found->second);
}

bool number(const std::string &word, std::uint64_t &out) {
    const auto *end = word.data() + word.size();
    const auto result = std::from_chars(word.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end && out <= longest_ms;
}

bool clip(const Words &words, std::size_t index, const Clips &clips, Step &step) {
    const auto found = clips.find(words[index]);
    if (found == clips.end()) {
        return false;
    }
    step.clip = found->second;
    return true;
}

bool arguments(const Words &words, const Clips &clips, Step &step) {
    using For = Step::For;
    constexpr std::array<std::pair<const char *, For>, 7> conditions{{
        {"online", For::online},
        {"listening", For::listening},
        {"thinking", For::thinking},
        {"playing", For::playing},
        {"idle", For::idle},
        {"offline", For::offline},
        {"said", For::said},
    }};
    const auto count = words.size() - 1;
    switch (step.action) {
    case Step::Do::wait: {
        const auto condition = count ? lookup(conditions, words[1]) : std::nullopt;
        step.condition = condition.value_or(For::online);
        step.ms = default_wait_ms;
        return condition && count <= 2 && (count < 2 || number(words[2], step.ms));
    }
    case Step::Do::sleep:
        return (count == 1 || count == 2) && number(words[1], step.ms) &&
               (count < 2 || number(words[2], step.jitter_ms));
    case Step::Do::say:
        return count == 1 && clip(words, 1, clips, step);
    case Step::Do::talk:
    case Step::Do::wake:
        return count == 0 || (count == 1 && clip(words, 1, clips, step));
    default:
        return count == 0;
    }
}

bool parse(const Words &words, const Clips &clips, Step &step) {
    using Do = Step::Do;
    constexpr std::array<std::pair<const char *, Do>, 10> actions{{
        {"wait", Do::wait},
        {"sleep", Do::sleep},
        {"talk", Do::talk},
        {"wake", Do::wake},
        {"greet", Do::greet},
        {"say", Do::say},
        {"finish", Do::finish},
        {"cancel", Do::cancel},
        {"drop", Do::drop},
        {"quit", Do::quit},
    }};
    const auto action = lookup(actions, words[0]);
    step.action = action.value_or(Do::quit);
    return action && arguments(words, clips, step);
}
} // namespace

Scenario parse_scenario(const std::string &text, const Clips &clips) {
    Scenario scenario;
    std::istringstream lines(text);
    std::string line;
    for (std::size_t number_of = 1; std::getline(lines, line); ++number_of) {
        std::istringstream rest(line.substr(0, line.find('#')));
        Words words;
        for (std::string word; rest >> word;) {
            words.push_back(word);
        }
        if (words.empty()) {
            continue;
        }
        Step step;
        if (!parse(words, clips, step)) {
            scenario.error_line = number_of;
            return scenario;
        }
        scenario.steps.push_back(std::move(step));
    }
    return scenario;
}

} // namespace mikrobi::app
