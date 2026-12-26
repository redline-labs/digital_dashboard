// sim: every simulated board, one per process.
//
//   sim list                       the boards
//   sim serve BOARD [options]      the board on the bus, its CAN on zenoh, the debugger for agents
//   sim run BOARD [options]        the board for a while, from the command line
//   sim serve BOARD --help         that board's options: each takes its own images
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/boards.h"
#include "app/join_board.h"
#include "cli/output.h"
#include "cli/program.h"

namespace {

void add_list_options(cxxopts::Options&) {
}

int run_list(cli::Context& context) {
    nlohmann::json boards = nlohmann::json::array();
    for (const sim::app::Board& board : sim::app::kBoards) {
        nlohmann::json verbs = nlohmann::json::array();
        std::string text;
        for (const cli::Verb& row : sim::app::kBoardVerbs) {
            if (sim::app::board_of(row.name) == board.name) {
                verbs.push_back(sim::app::verb_of(row.name));
                text += (text.empty() ? "" : ", ") + std::string(sim::app::verb_of(row.name));
            }
        }
        if (context.json()) {
            nlohmann::json row = board.spec != nullptr
                                     ? sim::common::to_json(*board.spec)
                                     : nlohmann::json{{"board", board.name}, {"summary", board.summary}};
            row["verbs"] = verbs;
            boards.push_back(std::move(row));
        } else {
            cli::out("{:<11} {} ({})", board.name, board.summary, text);
        }
    }
    if (context.json()) {
        cli::out("{}", boards.dump(2));
    }
    return cli::kOk;
}

constexpr std::array<cli::Verb, 1> kOwnVerbs{{{"list", "The boards, and what each can do", add_list_options, run_list}}};
constexpr auto kVerbs = sim::app::concat(kOwnVerbs, sim::app::kBoardVerbs);

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args = sim::app::join_board({argv, argv + argc});
    if (const std::string_view verb = sim::app::verb_without_board(args); !verb.empty()) {
        cli::out("Usage: sim {} BOARD [options]\n\nBoards:", verb);
        for (const sim::app::Board& board : sim::app::kBoards) {
            if (sim::app::has_row(verb, board.name)) {
                cli::out("  {:<11} {}", board.name, board.summary);
            }
        }
        const bool asked = std::ranges::any_of(args, [](const std::string& arg) {
            return arg == "-h" || arg == "--help" || arg == "help";
        });
        return asked ? cli::kOk : cli::kUsage;
    }
    std::vector<char*> pointers;
    for (std::string& arg : args) {
        pointers.push_back(arg.data());
    }
    pointers.push_back(nullptr);
    const cli::Program program("sim", "Emulated hardware running its own firmware", kVerbs);
    return program.run(int(args.size()), pointers.data());
}
