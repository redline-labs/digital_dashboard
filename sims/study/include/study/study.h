// Working out what a firmware does: its functions as C, with what has been found out about them applied, and a way to say
// more. The decompiler (sims/decompile) knows no names and the store (sims/annotations) no code; this is both.
//
// Its methods take and return JSON, for an agent (study/methods.h) and the command line (study/run.h) alike.
#pragma once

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
#include "study/runs.h"

namespace sim::study {

using json = nlohmann::json;

class Study {
   public:
    // `roots`: functions that no code calls, as its vectors name them. What they call is found from there. Throws
    // std::runtime_error when the store holds something the decompiler does not take.
    Study(decompile::Program& program, std::vector<uint32_t> roots, annotations::Store& store);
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

   private:
    using Annotations = std::vector<annotations::Annotation>;
    struct Analysis {
        std::vector<decompile::Reference> references;
        std::vector<decompile::Range> code;
        std::vector<std::string> warnings;
        std::vector<std::string> not_found;
        std::vector<std::string> parameters;  // found in its code
        std::vector<uint32_t> jumps;
        std::vector<std::string> kept;        // registers that it leaves alone; once settled, those it calls as well
        std::string error;                    // it could not be decompiled
        bool settled = false;  // done with what the functions it calls were found to take
    };
    struct Thing {  // a named place in memory
        uint32_t address = 0;
        uint32_t size = 1;
        annotations::Kind kind{};
        std::string name;
        std::string_view type;  // of a register of the chip, of which the store says nothing
    };
    using Place = std::pair<annotations::Kind, std::string>;
    using Fields = std::map<std::string, const annotations::Annotation*, std::less<>>;

    std::unique_ptr<decompile::Decompiler> declare(const Annotations& all) const;
    std::string check(const Annotations& all);  // for the store: and keeps the decompiler it made
    void adopt(Annotations all);
    void refresh();  // another process may have changed the store
    void forget(const annotations::Change& change);

    decompile::Function decompile(uint32_t address);
    const Analysis& analyse(uint32_t address);
    Analysis analysis_of(uint32_t address);
    void analyse_all();
    void settle();
    void expect(uint32_t address, const Analysis& a);
    bool has_prototype(uint32_t address) const;

    // Of a function, going by its instructions: what ran, and what never did.
    json seen_of(uint32_t address, const std::vector<decompile::Range>& code) const;
    // Its data, and `f`(kind, to, count) for each use of memory that was seen in it
    json data_of(const decompile::Function& f) const;
    void each_access(const std::vector<decompile::Range>& code,
                     const std::function<void(decompile::Reference::Kind, uint32_t to, uint64_t count)>& f) const;
    // Each stretch of code by its first address: its last, and the function it belongs to
    using Owners = std::map<uint32_t, std::pair<uint32_t, uint32_t>>;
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
    json source() const;  // the part of symbols() that is the C

    decompile::Program& program_;
    const std::vector<uint32_t> roots_;
    annotations::Store& store_;
    Runs runs_;

    int64_t version_ = 0;
    Annotations all_;
    std::map<Place, Fields> index_;  // into all_
    std::map<uint32_t, Thing> things_;
    std::map<std::string, uint32_t, std::less<>> by_name_;
    std::unique_ptr<decompile::Decompiler> decompiler_;
    std::unique_ptr<decompile::Decompiler> checked_;  // of a change that is about to be committed

    std::set<uint32_t> functions_;  // that the analyses know of (expect_functions)
    std::map<uint32_t, Analysis> analyses_;
    bool complete_ = false;  // every function that can be found is in analyses_
};

}  // namespace sim::study
