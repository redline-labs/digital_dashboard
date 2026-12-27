// What a study keeps of each function of a program, and what a change of the annotations means for it.
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "annotations/store.h"
#include "decompile/decompiler.h"

namespace sim::study {

struct Analysis {
    enum class State : uint8_t {
        Stale,    // of before something changed: it has to be looked at again
        Found,    // where its code goes is known
        Settled,  // and the rest, with what the functions it calls were found to take
    };
    State state = State::Stale;

    // ---- where its code goes, by itself; each once, in order
    std::vector<uint32_t> calls;
    std::vector<uint32_t> tails;     // of those, what it only jumps to: calls because it is known as a function
    std::vector<uint32_t> leads_to;  // pointers to what it calls
    std::vector<decompile::Reference> calls_at;  // the instructions that do
    std::vector<uint32_t> jumps;     // to what is not known to be a function
    decompile::Flow flow;

    // ---- the rest
    std::vector<decompile::Reference> references;
    std::vector<uint32_t> constants;
    std::vector<decompile::Range> code;
    std::vector<std::string> warnings;
    std::vector<std::string> not_found;
    std::vector<std::string> parameters;  // found in its code
    std::vector<std::string> kept;        // registers that it leaves alone; once settled, those it calls as well
    std::string error;                    // it could not be decompiled
    std::vector<uint32_t> given;          // of its calls, those that something was known of
    std::vector<uint32_t> never;          // of its calls, those that were known not to come back
    bool whole = false;                   // it was all there when it was found: it calls nothing

    // What its callers were told of it, while it is being looked at again
    std::optional<decompile::Callee> told{};

    bool operator==(const Analysis&) const = default;
};

// What is different between two states of the annotations, as far as it can matter to an analysis: a name or a comment
// changes the C and nothing that is kept of it. A type that changed is a change of all that is of it.
struct Changes {
    std::set<uint32_t> functions{};   // inside of them: a switch, a local variable
    std::set<uint32_t> prototypes{};  // of these
    std::set<uint32_t> data{};        // these places in memory
    std::set<uint32_t> entries{};   // functions that were not annotated at all, or are not any more
    // What is volatile. That can matter to any function: one that reads a place and does nothing with it says so only
    // if it is.
    bool volatiles = false;
    bool empty() const { return *this == Changes{}; }
    bool operator==(const Changes&) const = default;
};
Changes changes_between(std::span<const annotations::Annotation> before,
                        std::span<const annotations::Annotation> after);

}  // namespace sim::study
