#include "study/methods.h"

#include <algorithm>
#include <array>
#include <span>

#include "host/control.h"

namespace sim::study {

namespace {

using agent_control::MethodKind;
using std::string_view_literals::operator""sv;

struct Row {
    const char* name;
    json (Study::*method)(const json&);
    MethodKind kind;
    std::string_view word;  // the parameter that a lone word on the command line is; "" if it cannot be one
    std::span<const std::string_view> parameters;
    const char* summary;
};

constexpr std::array kFunction{"at"sv, "disassembly"sv};
constexpr std::array kWorklist{"what"sv, "limit"sv};
constexpr std::array kSearch{"query"sv, "in_c"sv, "limit"sv};
constexpr std::array kTypes{"name"sv};
constexpr std::array kXrefs{"at"sv, "limit"sv};
constexpr std::array kHistory{"at"sv, "kind"sv, "limit"sv};
constexpr std::array kAnnotate{"author"sv, "reason"sv, "edits"sv};
constexpr std::array kUndo{"change"sv, "author"sv};
constexpr std::array kPath{"path"sv};
constexpr std::array kRuns{"only_in"sv};
constexpr std::array kRunsAdd{"path"sv, "name"sv};
constexpr std::array kRunsRemove{"name"sv};
constexpr std::array kImport{"path"sv, "author"sv, "reason"sv, "replace_confirmed"sv};

constexpr std::array<Row, 15> kMethods{{
    {"status", &Study::status, MethodKind::kReadOnly, "", {},
     "how much is found, named and confirmed, and the file it is kept in"},
    {"function", &Study::function, MethodKind::kReadOnly, "at", kFunction,
     "{at: address or name, disassembly?}: a function as C, what it calls and uses, and who calls it"},
    {"worklist", &Study::worklist, MethodKind::kReadOnly, "what", kWorklist,
     "{what=functions|data|problems|never_ran, limit=40}: what is left to find out, the most used first"},
    {"search", &Study::search, MethodKind::kReadOnly, "query", kSearch,
     "{query, in_c?, limit=50}: in names, types, comments and evidence, or in every function's C"},
    {"types", &Study::types, MethodKind::kReadOnly, "name", kTypes,
     "{name?}: the structs and enums, their sizes and what is of them"},
    {"xrefs", &Study::xrefs, MethodKind::kReadOnly, "at", kXrefs,
     "{at, limit=200}: every call, read, write and use of the address of something"},
    {"history", &Study::history, MethodKind::kReadOnly, "at", kHistory,
     "{at?, kind?, limit=20}: the changes, the newest first; of one thing, only what they said of it"},
    {"annotate", &Study::annotate, MethodKind::kMutating, "", kAnnotate,
     "{author, reason?, edits: [{kind, at, function?, status?, evidence?, replace_confirmed?, and the fields}]}: applied "
     "whole or not at all. function: name, prototype, comment; data: name, type, comment, volatile; type: definition, "
     "comment; local: name, type; comment: text; switch: targets. null removes one"},
    {"undo", &Study::undo, MethodKind::kMutating, "", kUndo, "{change, author}: puts back what a change replaced"},
    {"runs", &Study::runs, MethodKind::kReadOnly, "only_in", kRuns,
     "{only_in?}: what was recorded in the simulator, or the functions that ran in that run and no other"},
    {"runs.add", &Study::runs_add, MethodKind::kMutating, "", kRunsAdd,
     "{path, name}: a recording (`sim run BOARD --profile`, or an agent's profile.save), named for what was done"},
    {"runs.remove", &Study::runs_remove, MethodKind::kMutating, "name", kRunsRemove, "{name}: forgets one"},
    {"export", &Study::export_text, MethodKind::kMutating, "path", kPath,
     "{path}: everything, as text that can be compared and merged"},
    {"import", &Study::import_text, MethodKind::kMutating, "", kImport,
     "{path, author, reason?, replace_confirmed?}: what an export wrote, as one change"},
    {"symbols", &Study::symbols, MethodKind::kMutating, "path", kPath,
     "{path}: the names and the C for the debugger, for `sim serve BOARD --symbols` or its method source.load"},
}};
static_assert(std::ranges::all_of(kMethods, [](const Row& r) {
    return r.word.empty() || std::ranges::find(r.parameters, r.word) != r.parameters.end();
}));

// One that is misspelt would otherwise be left out without a word.
void only_known(const Row& row, const json& params) {
    if (!params.is_object()) {
        return;  // (none)
    }
    for (const auto& [name, value] : params.items()) {
        // (_timeout_ms and the like are between the client and the socket)
        if (!name.starts_with('_') && std::ranges::find(row.parameters, name) == row.parameters.end()) {
            throw common::ControlError(common::ControlErrorReason::BadParams,
                                       std::string(row.name) + " takes no \"" + name + "\": " + row.summary);
        }
    }
}

}  // namespace

void register_methods(agent_control::Dispatcher& dispatcher, Study& study) {
    common::ControlMethods d(dispatcher);
    for (const Row& row : kMethods) {
        d.add(row.name, row.summary,
              [&study, &row](const json& params) {
                  only_known(row, params);
                  return (study.*row.method)(params);
              },
              row.kind);
    }
}

std::string_view word_parameter(std::string_view method) {
    const auto* const row = std::ranges::find(kMethods, method, [](const Row& r) { return std::string_view(r.name); });
    return row != kMethods.end() ? row->word : "";
}

}  // namespace sim::study
