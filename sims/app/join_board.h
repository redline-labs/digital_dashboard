// The command line's "serve pdm32" as the one word libs/cli looks a verb up by.
#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "app/boards.h"

namespace sim::app {

// The first word that is a board's verb takes the word after it. Options may stand before the verb, not between it and
// the board. A verb with no board after it stays as it is, which no row matches.
inline std::vector<std::string> join_board(std::vector<std::string> args) {
    for (size_t k = 1; k + 1 < args.size(); ++k) {
        if (is_board_verb(args[k])) {
            if (!args[k + 1].starts_with('-')) {
                args[k] += " " + args[k + 1];
                args.erase(args.begin() + std::ptrdiff_t(k) + 1);
            }
            break;
        }
    }
    return args;
}

// Of join_board's result: the verb that was given no board, or nothing.
inline std::string_view verb_without_board(const std::vector<std::string>& joined) {
    const auto it = std::ranges::find_if(joined, [](const std::string& arg) { return is_board_verb(verb_of(arg)); });
    return it != joined.end() && is_board_verb(*it) ? std::string_view(*it) : std::string_view{};
}

}  // namespace sim::app
