#pragma once

#include <string_view>

namespace util::operator_commands {

enum class Action {
    Help,
    Status,
    Quit,
    Unknown,
};

inline Action parse(std::string_view line) noexcept {
    if (line == "/help") return Action::Help;
    if (line == "/status") return Action::Status;
    if (line == "/quit") return Action::Quit;
    return Action::Unknown;
}

inline constexpr std::string_view helpText() noexcept {
    return "Commands: /help, /status, /quit";
}

}   // namespace util::operator_commands
