// Working out what a firmware does: its functions as C, with what has been found out about them applied, and a way to say
// more. The decompiler (sims/decompile) knows no names and the store (sims/annotations) no code; this is both.
//
// Its methods take and return JSON, for an agent (study/methods.h) and the command line (study/run.h) alike.
#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "annotations/store.h"
#include "decompile/decompiler.h"
#include "study/analysis.h"
#include "study/runs.h"

namespace sim::study {

using json = nlohmann::json;

class Workers;

// Where a program's functions are looked for: pointers to them (decompile::Program::enter). What they call is found
// from there.
struct Entries {
    std::vector<uint32_t> roots;       // that no code calls, as its vectors name them: nothing goes in or comes out
    std::vector<uint32_t> pointed_to{};  // that something in the program has a pointer to
};

// What was found is kept beside the store for the next time, if that took long. `build` tells this build of the program
// from any other, which may find something else; without it nothing is kept.
struct Keeping {
    std::string build;
    std::chrono::duration<double> long_enough = std::chrono::seconds(2);
};

class Study {
   public:
    // Throws std::runtime_error when the store holds something the decompiler does not take.
    Study(decompile::Program& program, const Entries& entries, annotations::Store& store, const Keeping& keeping = {});
    ~Study();

    json status(const json& params = {});
    // {at, disassembly?}: a function as C, and what it uses and is used by
    json function(const json& params);
    // {author, reason?, edits: [...]}: all of them, or none
    json annotate(const json& params);
    json undo(const json& params);
    json history(const json& params);
    // {what: functions | data | problems, limit?}: what is left to find out, the most used first
    json worklist(const json& params);
    json search(const json& params);
    json types(const json& params);
    json xrefs(const json& params);
    json export_text(const json& params);
    json import_text(const json& params);
    // For the debugger, as `sim serve --symbols` reads it: the table of symbols, and the C with where its lines and
    // variables are (common/debug/source.h).
    json symbols(const json& params);

    // What was seen in the simulator: the recordings, or {only_in}: the functions that ran in that one alone
    json runs(const json& params);
    json runs_add(const json& params);
    json runs_remove(const json& params);

    // How often it had to analyse a function so far, not counting those that it was asked to show.
    size_t looked_at() const { return looked_at_; }

   private:
    using Annotations = std::vector<annotations::Annotation>;
    struct Thing {  // a named place in memory
        uint32_t address = 0;
        uint32_t size = 1;
        annotations::Kind kind{};
        std::string name;
        std::string_view type;  // of a register of the chip, of which the store says nothing
    };
    using Place = std::pair<annotations::Kind, std::string>;
    using Fields = std::map<std::string, const annotations::Annotation*, std::less<>>;

    std::unique_ptr<decompile::Decompiler> declare(const Annotations& all, decompile::Program& program) const;
    std::string check(const Annotations& all);  // for the store: and keeps the decompiler it made
    void adopt(Annotations all);
    void refresh();  // another process may have changed the store
    std::vector<decompile::Range> extents_of(const std::set<uint32_t>& data) const;
    // `places`: where the data that changed is, and was
    void outdate(const Changes& changes, std::vector<decompile::Range> places);

    uint32_t pointer_of(uint32_t address) const;
    decompile::Program& program_in(uint32_t function) const;  // for its instructions
    bool is_code(uint32_t address) const;
    decompile::Function decompile(uint32_t address);
    decompile::Function decompile(decompile::Decompiler& decompiler, uint32_t address) const;
    decompile::Callee told_of(uint32_t address, const Analysis& a) const;  // to its callers
    std::vector<decompile::Callee> known_of(const std::vector<uint32_t>& calls,
                                             const std::vector<decompile::Reference>& calls_at,
                                             const std::vector<uint32_t>& given) const;
    // Where its code goes, and the rest if `whole`. (`program`: the decompiler's)
    Analysis analysis_of(decompile::Decompiler& decompiler, const decompile::Program& program, uint32_t address,
                         const std::vector<decompile::Callee>& callees, decompile::Decompiler::Extent extent) const;
    Workers& workers();
    // `f` for each that could be decompiled, on several threads: which it is in what this returns.
    std::vector<uint32_t> each_function(const std::function<void(size_t k, const decompile::Function&)>& f);
    void analyse_all();
    // What is reached from `entries` by calls that are not only jumps
    std::set<uint32_t> called_from(const std::set<uint32_t>& entries) const;
    void expect_functions(const std::set<uint32_t>& functions);
    std::vector<uint32_t> from_the_bottom() const;
    void find_those_that_never_return();
    void settle();
    bool has_prototype(uint32_t address) const;

    // Of a function, going by its instructions: what ran, and what never did.
    json seen_of(uint32_t address, const std::vector<decompile::Range>& code) const;
    // Its data, and `f`(kind, to, count) for each use of memory that was seen in it
    json data_of(const decompile::Function& f) const;
    void each_access(const std::vector<decompile::Range>& code,
                     const std::function<void(decompile::Reference::Kind, uint32_t to, uint64_t count)>& f) const;
    // Each stretch of code by its first address: its last, and the function it belongs to
    using Owners = std::map<uint32_t, std::pair<uint32_t, uint32_t>>;
    Owners owners(const std::set<uint32_t>& functions) const;  // of these
    Owners owners() const;
    static std::optional<uint32_t> owner(const Owners& owners, uint32_t at);
    // Jumps that were seen to go where the function's C does not have them go, by function: from, to
    std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> lost_jumps() const;
    uint64_t times_seen_at(uint32_t instruction) const;

    const Fields* fields_of(annotations::Kind kind, const std::string& key) const;
    std::string value_of(annotations::Kind kind, const std::string& key, std::string_view field) const;
    const Thing* thing_at(uint32_t address) const;  // the one that contains it
    std::string name_of(uint32_t address) const;    // "" if there is none
    std::optional<uint32_t> resolve(const std::string& text) const;
    uint32_t address_param(const json& params, const char* name) const;
    json describe(uint32_t address) const;
    json fields_json(annotations::Kind kind, const std::string& key) const;
    std::vector<annotations::Edit> parse_edit(const json& edit);
    json applied(int64_t change);
    json source();  // the part of symbols() that is the C

    decompile::Program& program_;
    std::set<uint32_t> roots_;
    std::map<uint32_t, uint32_t> entries_;   // by address: pointers to those that were given
    std::map<uint32_t, uint32_t> pointers_;  // and to those that were found
    annotations::Store& store_;
    Runs runs_;

    int64_t version_ = 0;
    Annotations all_;
    std::map<Place, Fields> index_;  // into all_
    std::map<uint32_t, Thing> things_;
    std::map<std::string, uint32_t, std::less<>> by_name_;
    std::unique_ptr<decompile::Decompiler> decompiler_;
    std::unique_ptr<decompile::Decompiler> checked_;  // of a change that is about to be committed

    std::unique_ptr<Workers> workers_;                // while there is something to do for them

    // that the analyses know of (expect_functions)
    std::shared_ptr<const std::set<uint32_t>> functions_ = std::make_shared<std::set<uint32_t>>();
    std::set<uint32_t> called_;  // of those, the ones that are more than jumped to
    std::map<uint32_t, Analysis> analyses_;
    std::set<uint32_t> never_;  // of those, the ones that do not come back
    bool complete_ = false;  // every function that can be found is in analyses_, and settled

    void remember();
    void keep();
    std::filesystem::path file_;  // for the next time; none if it is empty
    std::string made_by_;
    const std::chrono::duration<double> long_enough_;
    std::chrono::duration<double> spent_{};  // on what is not in it
    size_t looked_at_ = 0;
    size_t kept_at_ = 0;
};

}  // namespace sim::study
