#include "study/study.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <sstream>
#include <tuple>

#include <spdlog/spdlog.h>

#include "common/files.h"
#include "host/control.h"

namespace sim::study {

namespace {

using annotations::address_key;
using annotations::Annotation;
using annotations::Change;
using annotations::Edit;
using annotations::Kind;
using annotations::parse_address;
using annotations::Status;
using common::ControlError;
using decompile::Reference;

[[noreturn]] void bad(const std::string& what) {
    throw ControlError(common::ControlErrorReason::BadParams, what);
}

std::string string_or(const json& params, const char* name, const std::string& fallback) {
    return common::optional_string(params, name).value_or(fallback);
}
size_t limit_of(const json& params, size_t fallback) {
    return size_t(common::optional_unsigned(params, "limit").value_or(fallback));
}
bool flag(const json& params, const char* name) {
    const auto it = params.find(name);
    if (it == params.end()) {
        return false;
    }
    if (!it->is_boolean()) {
        bad(std::string(name) + ": true or false");
    }
    return it->get<bool>();
}

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return s;
}

const char* kind_text(Reference::Kind kind) {
    switch (kind) {
        case Reference::Kind::Call: return "call";
        case Reference::Kind::Read: return "read";
        case Reference::Kind::Write: return "write";
        case Reference::Kind::Address: return "address";
    }
    return "?";
}

// "FUNCTION/REST": the keys of what is inside a function
const char* kind_text(decompile::Type::Kind kind) {
    using K = decompile::Type::Kind;
    switch (kind) {
        case K::Unknown: return "unknown";
        case K::Void: return "void";
        case K::Bool: return "bool";
        case K::Signed: return "signed";
        case K::Unsigned: return "unsigned";
        case K::Float: return "float";
        case K::Enum: return "enum";
        case K::Pointer: return "pointer";
        case K::Array: return "array";
        case K::Struct: return "struct";
        case K::Union: return "union";
        case K::Code: return "code";
    }
    return "?";
}

std::pair<uint32_t, std::string> split_key(const std::string& key) {
    const size_t slash = key.find('/');
    const auto function = parse_address(key.substr(0, slash));
    if (slash == std::string::npos || !function) {
        throw std::runtime_error("\"" + key + "\" does not say FUNCTION/PLACE");
    }
    return {*function, key.substr(slash + 1)};
}
uint32_t address_of(const std::string& key) {
    const auto address = parse_address(key);
    if (!address) {
        throw std::runtime_error("\"" + key + "\" is not an address");
    }
    return *address;
}
bool in_function(Kind kind) {
    return kind == Kind::Local || kind == Kind::Comment || kind == Kind::Switch;
}

// Of one thing alone if `kind` says so: an import is a change of thousands of edits.
json change_json(const Change& c, std::optional<Kind> kind, const std::string& key) {
    json steps = json::array();
    for (const Change::Step& s : c.steps) {
        if (kind && (s.kind != *kind || s.key != key)) {
            continue;
        }
        json step{{"kind", annotations::kind_name(s.kind)}, {"key", s.key}, {"field", s.field},
                  {"before", s.before ? json(*s.before) : json()}, {"after", s.after ? json(*s.after) : json()}};
        if (s.after) {
            step["status"] = annotations::status_name(s.status);
            if (!s.evidence.empty()) {
                step["evidence"] = s.evidence;
            }
        }
        steps.push_back(std::move(step));
    }
    const std::chrono::sys_time<std::chrono::seconds> at{std::chrono::seconds(c.at_ns / 1'000'000'000)};
    json out{{"change", c.id}, {"at", std::format("{:%FT%TZ}", at)}, {"author", c.author}, {"reason", c.reason},
             {"edits", std::move(steps)}};
    if (const size_t others = c.steps.size() - out["edits"].size(); others != 0) {
        out["other_edits"] = others;
    }
    if (c.undoes) {
        out["undoes"] = *c.undoes;
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------------- what the store says

Study::Study(decompile::Program& program, std::vector<uint32_t> roots, annotations::Store& store)
    : program_(program), roots_(std::move(roots)), store_(store), runs_(store.path(), store.firmware()) {
    runs_.refresh();
    version_ = store_.version();
    adopt(store_.all());
}
Study::~Study() = default;

std::unique_ptr<decompile::Decompiler> Study::declare(const Annotations& all) const {
    std::map<Place, std::map<std::string, std::string, std::less<>>> things;
    for (const Annotation& a : all) {
        things[{a.kind, a.key}][a.field] = a.value;
    }
    const auto field = [](const auto& fields, std::string_view name) {
        const auto it = fields.find(name);
        return it != fields.end() ? it->second : std::string();
    };
    // Each kind in turn: a type before what is of it, a name before what is inside.
    const auto each = [&](Kind kind, auto&& f) {
        for (const auto& [place, fields] : things) {
            if (place.first == kind) {
                try {
                    f(place.second, fields);
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error(std::string(annotations::kind_name(kind)) + " " + place.second + ": " + e.what());
                }
            }
        }
    };

    auto d = std::make_unique<decompile::Decompiler>(program_);
    std::vector<std::pair<std::string, std::string>> definitions;
    each(Kind::Type, [&](const std::string& key, const auto& fields) {
        const std::string definition = field(fields, "definition");
        if (definition.empty()) {
            throw std::runtime_error("it needs a definition");
        }
        definitions.emplace_back(key, definition);
    });
    d->add_types(std::move(definitions));
    each(Kind::Data, [&](const std::string& key, const auto& fields) {
        if (fields.contains("volatile")) {
            const uint32_t at = address_of(key);
            const std::string type = field(fields, "type");
            d->declare_volatile({at, at + (type.empty() ? program_.language().int_size : d->size_of(type)) - 1});
        }
    });
    each(Kind::Function, [&](const std::string& key, const auto& fields) {
        const uint32_t at = address_of(key);
        d->declare_function(at, field(fields, "name"), field(fields, "prototype"));
        if (const std::string text = field(fields, "comment"); !text.empty()) {
            d->comment(at, at, text);
        }
    });
    for (const uint32_t root : roots_) {  // nobody calls it, so nothing goes in and nothing comes out
        const auto it = things.find({Kind::Function, address_key(root)});
        if (it == things.end() || field(it->second, "prototype").empty()) {
            d->declare_function(root, it == things.end() ? "" : field(it->second, "name"), "void f(void)");
        }
    }
    std::vector<decompile::Range> taken;
    each(Kind::Data, [&](const std::string& key, const auto& fields) {
        const std::string type = field(fields, "type");
        std::string name = field(fields, "name");
        if (name.empty() && !type.empty()) {
            name = "DAT_" + key;
        }
        if (!name.empty()) {
            const uint32_t at = address_of(key);
            d->declare_data(at, name, type);
            taken.push_back({at, at + (type.empty() ? program_.language().int_size : d->size_of(type)) - 1});
        }
    });
    for (const decompile::ChipRegister& r : program_.language().chip_registers) {
        if (std::ranges::none_of(taken, [&r](const decompile::Range& t) {
                return t.first < r.address + r.size && r.address <= t.last;
            })) {
            d->declare_data(r.address, std::string(r.name), std::string(r.type()));
        }
    }
    each(Kind::Comment, [&](const std::string& key, const auto& fields) {
        const auto [function, at] = split_key(key);
        d->comment(function, address_of(at), field(fields, "text"));
    });
    each(Kind::Switch, [&](const std::string& key, const auto& fields) {
        const auto [function, at] = split_key(key);
        std::vector<uint32_t> targets;
        std::istringstream list(field(fields, "targets"));
        for (std::string target; std::getline(list, target, ',');) {
            targets.push_back(address_of(target));
        }
        d->override_switch(function, address_of(at), targets);
    });
    each(Kind::Local, [&](const std::string& key, const auto& fields) {
        const auto [function, place] = split_key(key);
        d->name_local(function, place, field(fields, "name"), field(fields, "type"));
    });
    return d;
}

std::string Study::check(const Annotations& all) {
    try {
        checked_ = declare(all);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

void Study::adopt(Annotations all) {
    const auto functions = [](const Annotations& of) {
        std::set<std::string> keys;
        for (const Annotation& a : of) {
            if (a.kind == Kind::Function) {
                keys.insert(a.key);
            }
        }
        return keys;
    };
    if (!std::ranges::includes(functions(all), functions(all_))) {
        functions_.clear();  // one that only an annotation knew is part of what jumps to it again
        analyses_.clear();
        complete_ = false;
    }
    decompiler_ = checked_ ? std::move(checked_) : declare(all);
    decompiler_->expect_functions(functions_);
    all_ = std::move(all);
    index_.clear();
    things_.clear();
    by_name_.clear();
    for (const Annotation& a : all_) {
        index_[{a.kind, a.key}].emplace(a.field, &a);
    }
    for (const auto& [place, fields] : index_) {
        const auto& [kind, key] = place;
        if (kind != Kind::Function && kind != Kind::Data) {
            continue;
        }
        Thing t{address_of(key), 1, kind, value_of(kind, key, "name"), ""};
        if (kind == Kind::Data) {
            const std::string type = value_of(kind, key, "type");
            t.size = type.empty() ? program_.language().int_size : decompiler_->size_of(type);
        }
        if (!t.name.empty()) {
            by_name_[t.name] = t.address;
        }
        // a function that is annotated as data as well stays a function
        if (const auto it = things_.find(t.address); it == things_.end() || kind == Kind::Function) {
            things_[t.address] = std::move(t);
        }
    }
    for (const decompile::ChipRegister& r : program_.language().chip_registers) {
        const auto next = things_.lower_bound(r.address);
        if (thing_at(r.address) == nullptr && (next == things_.end() || next->first >= r.address + r.size)) {
            things_[r.address] = {r.address, r.size, Kind::Data, std::string(r.name), r.type()};
            by_name_.try_emplace(std::string(r.name), r.address);
        }
    }
    for (const auto& [address, a] : analyses_) {
        if (a.settled) {
            expect(address, a);
        }
    }
}

bool Study::has_prototype(uint32_t address) const {
    return !value_of(Kind::Function, address_key(address), "prototype").empty() || std::ranges::contains(roots_, address);
}

void Study::expect(uint32_t address, const Analysis& a) {
    if (!a.error.empty() || !a.warnings.empty()) {
        return;  // it may not have been seen whole
    }
    if (!has_prototype(address)) {
        decompiler_->expect_parameters(address, a.parameters);
    }
    decompiler_->expect_kept(address, a.kept);
}

void Study::forget(const Change& change) {
    for (const Change::Step& s : change.steps) {
        const bool says_nothing = s.field == "name" || s.field == "comment" || s.field == "text";
        if (in_function(s.kind)) {
            const uint32_t function = split_key(s.key).first;
            if (s.kind != Kind::Comment) {
                if (says_nothing || (s.kind == Kind::Local && has_prototype(function))) {
                    analyses_.erase(function);
                } else {
                    analyses_.clear();  // it may be found to take or change something else, which is for its callers
                }
                complete_ = false;
            }
        } else if (s.kind == Kind::Function && !analyses_.contains(address_of(s.key))) {
            complete_ = false;  // one that nothing had led to
        } else if (!says_nothing) {
            analyses_.clear();
            complete_ = false;
        }
    }
}

void Study::refresh() {
    if (runs_.refresh()) {
        complete_ = false;  // it may lead to functions that nothing had
    }
    const int64_t now = store_.version();
    if (now == version_) {
        return;
    }
    checked_.reset();
    for (const Change& c : store_.history(size_t(now - version_))) {
        forget(c);
    }
    version_ = now;
    adopt(store_.all());
}

const Study::Fields* Study::fields_of(Kind kind, const std::string& key) const {
    const auto it = index_.find({kind, key});
    return it != index_.end() ? &it->second : nullptr;
}
std::string Study::value_of(Kind kind, const std::string& key, std::string_view field) const {
    const Fields* const fields = fields_of(kind, key);
    if (fields == nullptr) {
        return "";
    }
    const auto it = fields->find(field);
    return it != fields->end() ? it->second->value : "";
}
json Study::fields_json(Kind kind, const std::string& key) const {
    json out = json::object();
    if (const Fields* const fields = fields_of(kind, key)) {
        for (const auto& [name, a] : *fields) {
            json& f = out[name] = {{"value", a->value}, {"status", annotations::status_name(a->status)}};
            if (!a->evidence.empty()) {
                f["evidence"] = a->evidence;
            }
        }
    }
    return out;
}

const Study::Thing* Study::thing_at(uint32_t address) const {
    auto it = things_.upper_bound(address);
    if (it == things_.begin()) {
        return nullptr;
    }
    --it;
    return address - it->first < it->second.size ? &it->second : nullptr;
}
std::string Study::name_of(uint32_t address) const {
    const Thing* const t = thing_at(address);
    if (t == nullptr || t->name.empty()) {
        return "";
    }
    return address == t->address ? t->name : std::format("{}+0x{:x}", t->name, address - t->address);
}
json Study::describe(uint32_t address) const {
    json out{{"at", address_key(address)}};
    if (const std::string name = name_of(address); !name.empty()) {
        out["name"] = name;
    }
    return out;
}

// A name, an address in hex, or what the decompiler calls a place without a name (func_0x00c00200, uRam0000fd08).
std::optional<uint32_t> Study::resolve(const std::string& text) const {
    if (const auto it = by_name_.find(text); it != by_name_.end()) {
        return it->second;
    }
    if (const auto address = parse_address(text)) {
        return address;
    }
    for (const std::string_view made_up : {"func_", "Ram", "DAT_"}) {
        if (const size_t at = text.find(made_up); at != std::string::npos) {
            return parse_address(std::string_view(text).substr(at + made_up.size()));
        }
    }
    return std::nullopt;
}
uint32_t Study::address_param(const json& params, const char* name) const {
    const std::string text = common::param_string(params, name);
    const auto address = resolve(text);
    if (!address) {
        bad(std::string(name) + ": \"" + text + "\" is neither an address in hex nor a name that is known");
    }
    return *address;
}

// ---------------------------------------------------------------------------------- analysis

decompile::Function Study::decompile(uint32_t address) {
    if (program_.instruction(address).length == 0) {
        bad("there is no instruction at " + address_key(address));
    }
    return decompiler_->decompile(address);
}

const Study::Analysis& Study::analyse(uint32_t address) {
    if (const auto it = analyses_.find(address); it != analyses_.end()) {
        return it->second;
    }
    return analyses_[address] = analysis_of(address);
}

Study::Analysis Study::analysis_of(uint32_t address) {
    Analysis a;
    try {
        decompile::Function f = decompile(address);
        a = {std::move(f.references), std::move(f.code), std::move(f.warnings), std::move(f.not_found),
             std::move(f.parameters), std::move(f.jumps), std::move(f.kept), "", false};
    } catch (const std::runtime_error& e) {
        a.error = e.what();
    }
    return a;
}

void Study::analyse_all() {
    if (complete_) {
        return;
    }
    std::deque<uint32_t> pending(roots_.begin(), roots_.end());
    for (const auto& [address, thing] : things_) {
        if (thing.kind == Kind::Function) {
            pending.push_back(address);
        }
    }
    for (const Runs::Branch& b : runs_.branches()) {
        if (b.way == Runs::Way::Call) {
            pending.push_back(b.to);
        }
    }
    std::set<uint32_t> seen;
    while (!pending.empty()) {
        for (; !pending.empty(); pending.pop_front()) {
            const uint32_t address = pending.front();
            if (!seen.insert(address).second || program_.instruction(address).length == 0) {
                continue;
            }
            for (const Reference& r : analyse(address).references) {
                if (r.kind == Reference::Kind::Call) {
                    pending.push_back(r.to);
                }
            }
        }
        // An address that was pushed and returned to is a function's, unless it is inside of one.
        const Owners known = owners();
        for (const Runs::Branch& b : runs_.branches()) {
            if (b.way == Runs::Way::Return && !seen.contains(b.to) && !owner(known, b.to)) {
                pending.push_back(b.to);
            }
        }
        // To jump to a function is to call it. Those that did before it was known to be one are looked at again.
        if (pending.empty() && functions_ != seen) {
            const std::set<uint32_t> before = std::exchange(functions_, seen);
            decompiler_->expect_functions(functions_);
            const auto is_new = [&](uint32_t to) { return seen.contains(to) && !before.contains(to); };
            for (const auto& [address, a] : analyses_) {
                if (std::ranges::any_of(a.jumps, [&](uint32_t to) { return to != address && is_new(to); })) {
                    pending.push_back(address);
                }
            }
            for (const uint32_t address : pending) {
                analyses_.erase(address);
                seen.erase(address);
            }
        }
    }
    std::erase_if(analyses_, [&](const auto& entry) { return !seen.contains(entry.first); });
    settle();
    complete_ = true;
}

// Once more, those that are called before those that call them, so that a caller knows what a function without a
// prototype takes, and which registers any function leaves alone. Where functions call each other in a ring, it starts at the lowest address.
void Study::settle() {
    std::vector<std::pair<uint32_t, bool>> stack;  // a function, and whether what it calls is done
    std::set<uint32_t> seen;
    for (const auto& entry : analyses_) {
        stack.emplace_back(entry.first, false);
        while (!stack.empty()) {
            const auto [address, called_done] = stack.back();
            stack.pop_back();
            const auto it = analyses_.find(address);
            if (it == analyses_.end() || it->second.settled || (!called_done && !seen.insert(address).second)) {
                continue;
            }
            std::set<uint32_t> calls;
            for (const Reference& r : it->second.references) {
                if (r.kind == Reference::Kind::Call) {
                    calls.insert(r.to);
                }
            }
            if (!called_done) {
                stack.emplace_back(address, true);
                for (const uint32_t to : calls | std::views::reverse) {
                    stack.emplace_back(to, false);
                }
                continue;
            }
            Analysis& a = it->second;
            if (!calls.empty()) {
                a = analysis_of(address);  // in its place: the outer loop is in this map
            }
            for (const uint32_t to : calls) {
                const auto called = analyses_.find(to);
                const bool known = called != analyses_.end() && called->second.settled && called->second.error.empty() &&
                                   called->second.warnings.empty();
                std::erase_if(a.kept, [&](const std::string& name) {
                    return !known || !std::ranges::contains(called->second.kept, name);
                });
            }
            a.settled = true;
            expect(address, a);
        }
    }
}

json Study::status(const json&) {
    refresh();
    analyse_all();
    size_t named = 0, confirmed = 0, prototypes = 0, problems = 0;
    for (const auto& [address, a] : analyses_) {
        const Fields* const fields = fields_of(Kind::Function, address_key(address));
        const auto name = fields != nullptr ? fields->find("name") : Fields::const_iterator{};
        if (fields != nullptr && name != fields->end()) {
            named++;
            confirmed += name->second->status == Status::Confirmed ? 1U : 0U;
        }
        prototypes += fields != nullptr && fields->contains("prototype") ? 1U : 0U;
        problems += a.error.empty() && a.warnings.empty() && a.not_found.empty() ? 0U : 1U;
    }
    const auto count = [this](Kind kind) {
        return std::ranges::count_if(index_, [kind](const auto& entry) { return entry.first.first == kind; });
    };
    return {{"board", store_.firmware().board},
            {"firmware", store_.firmware().hash},
            {"store", store_.path().string()},
            {"change", version_},
            {"functions",
             {{"found", analyses_.size()}, {"named", named}, {"names_confirmed", confirmed}, {"prototypes", prototypes},
              {"with_problems", problems}}},
            {"data", count(Kind::Data)},
            {"types", count(Kind::Type)},
            {"locals", count(Kind::Local)},
            {"runs", runs_.names()}};
}

// ---------------------------------------------------------------------------------- what was seen in the simulator

namespace {
template <class Range>
json keys(const Range& addresses) {
    json out = json::array();
    for (const uint32_t a : addresses) {
        out.push_back(address_key(a));
    }
    return out;
}
}  // namespace

Study::Owners Study::owners() const {
    Owners out;
    for (const auto& [function, a] : analyses_) {
        for (const decompile::Range& r : a.code) {
            out.emplace(r.first, std::pair(r.last, function));
        }
    }
    return out;
}
std::optional<uint32_t> Study::owner(const Owners& owners, uint32_t at) {
    auto it = owners.upper_bound(at);
    if (it == owners.begin()) {
        return std::nullopt;
    }
    --it;
    return at <= it->second.first ? std::optional(it->second.second) : std::nullopt;
}

uint64_t Study::times_seen_at(uint32_t at) const {
    const Runs::Instruction* const first = runs_.instruction(at);
    return first != nullptr ? first->count : 0;
}

std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> Study::lost_jumps() const {
    std::map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> out;
    const Owners known = owners();
    for (const Runs::Branch& b : runs_.branches()) {
        const auto from = owner(known, b.from);
        if (b.way == Runs::Way::Jump && from && !owner(known, b.to)) {
            out[*from].emplace_back(b.from, b.to);
        }
    }
    return out;
}

void Study::each_access(const std::vector<decompile::Range>& code,
                        const std::function<void(Reference::Kind, uint32_t, uint64_t)>& f) const {
    for (const Reference::Kind kind : {Reference::Kind::Read, Reference::Kind::Write}) {
        for (const decompile::Range& r : code) {
            for (auto it = runs_.accesses().lower_bound({kind, r.first, 0});
                 it != runs_.accesses().end() && it->first.kind == kind && it->first.from <= r.last; ++it) {
                f(kind, it->first.to, it->second);
            }
        }
    }
}

json Study::seen_of(uint32_t address, const std::vector<decompile::Range>& code) const {
    json out{{"ran_in", json::array()}};
    const Runs::Instruction* const first = runs_.instruction(address);
    if (first == nullptr) {
        return out;
    }
    for (size_t k = 0; k < runs_.names().size(); k++) {
        if (first->runs.at(k)) {
            out["ran_in"].push_back(runs_.names()[k]);
        }
    }
    out["times"] = first->count;
    std::vector<decompile::Range> never;
    std::vector<uint32_t> always_taken;
    std::vector<uint32_t> never_taken;
    size_t total = 0;
    size_t ran = 0;
    for (const decompile::Range& r : code) {
        bool gap = false;
        for (uint32_t at = r.first; at <= r.last;) {
            const uint32_t length = program_.instruction(at).length;
            if (length == 0) {
                break;
            }
            total++;
            if (const Runs::Instruction* const i = runs_.instruction(at)) {
                ran++;
                gap = false;
                if (i->conditional && i->taken == 0) {
                    never_taken.push_back(at);
                } else if (i->conditional && i->taken == i->count) {
                    always_taken.push_back(at);
                }
            } else if (gap) {
                never.back().last = at;
            } else {
                gap = true;
                never.push_back({at, at});
            }
            at += length;
        }
    }
    out["instructions"] = {{"of", total}, {"ran", ran}};
    out["never_ran"] = json::array();
    for (const decompile::Range& r : never) {
        out["never_ran"].push_back(r.first == r.last ? address_key(r.first) : address_key(r.first) + "-" + address_key(r.last));
    }
    out["always_taken"] = keys(always_taken);
    out["never_taken"] = keys(never_taken);
    return out;
}

json Study::data_of(const decompile::Function& f) const {
    struct Use {
        uint32_t last = 0;
        std::set<std::string> in_code;
        std::set<std::string> seen;
    };
    std::map<uint32_t, Use> data;
    for (const Reference& r : f.references) {
        if (r.kind != Reference::Kind::Call) {
            const Thing* const t = thing_at(r.to);
            Use& use = data[t != nullptr ? t->address : r.to];
            use.in_code.insert(kind_text(r.kind));
        }
    }
    // What was seen of it; and what a pointer led to, which the code does not say. Of that, places that nobody has
    // named and that follow each other are one: it is an array more often than not.
    std::map<uint32_t, std::set<std::string>> led_to;
    each_access(f.code, [&](Reference::Kind kind, uint32_t to, uint64_t) {
        const Thing* const t = thing_at(to);
        if (t != nullptr) {
            data[t->address].seen.insert(kind_text(kind));
        } else if (const auto it = data.find(to); it != data.end() && !it->second.in_code.empty()) {
            it->second.seen.insert(kind_text(kind));
        } else {
            led_to[to].insert(kind_text(kind));
        }
    });
    Use* open = nullptr;
    for (const auto& [at, uses] : led_to) {
        if (open != nullptr && at - open->last <= 2 && open->seen == uses) {
            open->last = at;
            continue;
        }
        open = &data[at];
        *open = {at, {}, uses};
    }
    json out = json::array();
    for (const auto& [at, use] : data) {
        json entry = describe(at);
        entry["use"] = use.in_code;
        if (!use.seen.empty()) {
            entry["seen"] = use.seen;
        }
        if (use.last > at) {
            entry["to"] = address_key(use.last);
        }
        for (const char* const field : {"type", "comment"}) {
            if (const std::string value = value_of(Kind::Data, address_key(at), field); !value.empty()) {
                entry[field] = value;
            }
        }
        out.push_back(std::move(entry));
    }
    return out;
}

json Study::runs(const json& params) {
    refresh();
    analyse_all();
    json out{{"runs", json::array()}};
    const std::string only = string_or(params, "only_in", "");
    if (!only.empty()) {
        const auto it = std::ranges::find(runs_.names(), only);
        if (it == runs_.names().end()) {
            bad("only_in: there is no run \"" + only + "\"");
        }
        const auto index = size_t(it - runs_.names().begin());
        out = {{"only_in", only}, {"functions", json::array()}};
        for (const auto& [address, a] : analyses_) {
            const Runs::Instruction* const first = runs_.instruction(address);
            if (first != nullptr && first->runs.at(index) && std::ranges::count(first->runs, true) == 1) {
                out["functions"].push_back(describe(address));
            }
        }
        return out;
    }
    std::vector<size_t> instructions(runs_.names().size());
    std::vector<size_t> functions(runs_.names().size());
    size_t in_any = 0;
    for (const auto& [at, i] : runs_.instructions()) {
        const bool entry = analyses_.contains(at);
        in_any += entry ? 1U : 0U;
        for (size_t k = 0; k < i.runs.size(); k++) {
            instructions[k] += i.runs[k] ? 1U : 0U;
            functions[k] += i.runs[k] && entry ? 1U : 0U;
        }
    }
    for (size_t k = 0; k < runs_.names().size(); k++) {
        out["runs"].push_back({{"name", runs_.names()[k]}, {"instructions", instructions[k]}, {"functions", functions[k]}});
    }
    out["functions"] = {{"found", analyses_.size()}, {"seen", in_any}};
    return out;
}

json Study::runs_add(const json& params) {
    const std::string name = common::param_string(params, "name");
    const bool replaced = runs_.add(name, common::param_string(params, "path"));
    json out = runs({});
    out["added"] = name;
    out["replaced"] = replaced;
    return out;
}

json Study::runs_remove(const json& params) {
    runs_.remove(common::param_string(params, "name"));
    return runs({});
}

// ---------------------------------------------------------------------------------- a function

json Study::function(const json& params) {
    refresh();
    const uint32_t address = address_param(params, "at");
    analyse_all();
    const decompile::Function f = decompile(address);

    json out = describe(address);
    out["c"] = f.c;
    out["annotations"] = fields_json(Kind::Function, address_key(address));

    std::map<uint32_t, bool> calls;  // and whether that is only known from having seen it
    std::map<uint32_t, bool> callers;
    const Owners known = owners();
    for (const Runs::Branch& b : runs_.branches()) {
        if (b.way != Runs::Way::Jump && analyses_.contains(b.to)) {
            const auto from = owner(known, b.from);
            if (from == address) {
                calls[b.to] = true;
            }
            if (from && b.to == address) {
                callers[*from] = true;
            }
        }
    }
    for (const Reference& r : f.references) {
        if (r.kind == Reference::Kind::Call) {
            calls[r.to] = false;
        }
    }
    for (const auto& [caller, a] : analyses_) {
        if (std::ranges::any_of(a.references,
                                [&](const Reference& r) { return r.kind == Reference::Kind::Call && r.to == address; })) {
            callers[caller] = false;
        }
    }
    const auto list = [this](const std::map<uint32_t, bool>& functions) {
        json all = json::array();
        for (const auto& [at, only_seen] : functions) {
            json entry = describe(at);
            if (only_seen) {
                entry["through"] = "a pointer";
            }
            all.push_back(std::move(entry));
        }
        return all;
    };
    out["calls"] = list(calls);
    out["called_by"] = list(callers);
    out["data"] = data_of(f);
    if (!runs_.empty()) {
        out["runs"] = seen_of(address, f.code);
        const auto lost = lost_jumps();
        if (const auto it = lost.find(address); it != lost.end()) {
            for (const auto& [from, to] : it->second) {
                out["runs"]["not_in_the_c"].push_back({{"from", address_key(from)}, {"to", address_key(to)}});
            }
        }
    }
    out["locals"] = json::array();
    for (const decompile::Local& l : f.locals) {
        json local{{"name", l.name}, {"type", l.type}};
        if (l.parameter) {
            local["parameter"] = true;
        } else {
            local["place"] = l.place;
        }
        out["locals"].push_back(std::move(local));
    }
    if (!f.warnings.empty()) {
        out["warnings"] = f.warnings;
    }
    if (!f.not_found.empty()) {
        out["not_found"] = f.not_found;
    }
    if (flag(params, "disassembly")) {
        std::string text;
        for (const decompile::Range& r : f.code) {
            for (uint32_t at = r.first; at <= r.last;) {
                const decompile::Program::Instruction in = program_.instruction(at);
                if (in.length == 0) {
                    break;
                }
                text += address_key(at) + "  " + in.text + "\n";
                at += in.length;
            }
        }
        out["disassembly"] = text;
    }
    return out;
}

// ---------------------------------------------------------------------------------- edits

std::vector<Edit> Study::parse_edit(const json& edit) {
    if (!edit.is_object()) {
        bad("an edit is an object");
    }
    const std::string kind_text = common::param_string(edit, "kind");
    const auto kind = annotations::parse_kind(kind_text);
    if (!kind) {
        bad("kind: function, data, type, local, comment or switch, not \"" + kind_text + "\"");
    }
    const std::string at = common::param_string(edit, "at");
    const auto status = annotations::parse_status(string_or(edit, "status", "inferred"));
    if (!status) {
        bad("status: inferred or confirmed");
    }

    std::string key;
    const auto function = [&] {
        const uint32_t address = address_param(edit, "function");
        if (program_.instruction(address).length == 0) {
            bad("there is no function at " + address_key(address));
        }
        return address;
    };
    switch (*kind) {
        case Kind::Function:
            key = address_key(address_param(edit, "at"));
            if (program_.instruction(address_of(key)).length == 0) {
                bad("there is no instruction at " + key);
            }
            break;
        case Kind::Data: key = address_key(address_param(edit, "at")); break;
        case Kind::Type: key = at; break;
        case Kind::Comment:
        case Kind::Switch: key = address_key(function()) + "/" + address_key(address_param(edit, "at")); break;
        case Kind::Local: {
            const uint32_t address = function();
            std::string place = at;
            if (!at.contains(':')) {  // the name it has in the C now
                analyse_all();
                const decompile::Function f = decompile(address);
                const auto it = std::ranges::find(f.locals, at, &decompile::Local::name);
                if (it == f.locals.end()) {
                    bad(address_key(address) + " has no local variable \"" + at + "\"");
                }
                if (it->parameter) {
                    bad("\"" + at + "\" is a parameter: give the function a prototype instead");
                }
                place = it->place;
            }
            key = address_key(address) + "/" + place;
            break;
        }
    }

    std::vector<Edit> out;
    for (const auto& [name, value] : edit.items()) {
        if (name == "kind" || name == "at" || name == "function" || name == "status" || name == "evidence" ||
            name == "replace_confirmed") {
            continue;
        }
        if (annotations::find_field(*kind, name) == nullptr) {
            bad("a " + kind_text + " has no \"" + name + "\"");
        }
        std::optional<std::string> text;
        if (value.is_string()) {
            text = value.get<std::string>();
        } else if (value.is_boolean()) {
            text = value.get<bool>() ? std::optional<std::string>("true") : std::nullopt;
        } else if (!value.is_null()) {
            bad(name + ": text, or null to remove it");
        }
        out.push_back({*kind, key, name, std::move(text), *status, string_or(edit, "evidence", ""),
                       flag(edit, "replace_confirmed")});
    }
    if (out.empty()) {
        bad("an edit of " + kind_text + " " + at + " that says nothing about it");
    }
    return out;
}

// After a change by us: what came of it.
json Study::applied(int64_t change) {
    json out{{"change", change}};
    if (change == 0) {
        checked_.reset();
        out["note"] = "nothing was different";
        return out;
    }
    const Change c = store_.history(1).at(0);
    if (c.id == change && change == version_ + 1) {
        forget(c);
        version_ = change;
        adopt(store_.all());
    } else {
        refresh();  // somebody else's came in between
    }
    out["edits"] = c.steps.size();
    std::set<uint32_t> functions;
    for (const Change::Step& s : c.steps) {
        if (s.kind == Kind::Local || s.kind == Kind::Switch) {
            functions.insert(split_key(s.key).first);
        }
    }
    json lost = json::array();
    for (const uint32_t address : functions) {
        for (const std::string& place : analyse(address).not_found) {
            lost.push_back({{"function", address_key(address)}, {"place", place}});
        }
    }
    if (!lost.empty()) {
        out["not_found"] = std::move(lost);  // it is kept, but shows nowhere
    }
    return out;
}

json Study::annotate(const json& params) {
    refresh();
    const auto edits = params.find("edits");
    if (edits == params.end() || !edits->is_array() || edits->empty()) {
        bad("edits: a list of them");
    }
    const std::string author = common::param_string(params, "author");
    std::vector<Edit> all;
    for (const json& edit : *edits) {
        std::ranges::move(parse_edit(edit), std::back_inserter(all));
    }
    return applied(store_.apply(all, author, string_or(params, "reason", ""), [this](const Annotations& a) { return check(a); }));
}

json Study::undo(const json& params) {
    refresh();
    return applied(store_.undo(int64_t(common::param_unsigned(params, "change")), common::param_string(params, "author"),
                               [this](const Annotations& a) { return check(a); }));
}

json Study::history(const json& params) {
    refresh();
    std::optional<Kind> kind;
    std::string key;
    if (params.contains("at")) {
        const std::string at = common::param_string(params, "at");
        const std::string kind_text = string_or(params, "kind", "");
        if (kind_text.empty() && !fields_of(Kind::Type, at)) {
            const uint32_t address = address_param(params, "at");
            const Thing* const t = thing_at(address);
            kind = t != nullptr ? t->kind : Kind::Function;
            key = address_key(address);
        } else {
            kind = kind_text.empty() ? Kind::Type : annotations::parse_kind(kind_text);
            if (!kind) {
                bad("kind: function, data, type, local, comment or switch");
            }
            key = *kind == Kind::Function || *kind == Kind::Data ? address_key(address_param(params, "at")) : at;
        }
    }
    json out = json::array();
    for (const Change& c : store_.history(limit_of(params, 20), kind, key)) {
        out.push_back(change_json(c, kind, key));
    }
    return {{"changes", std::move(out)}};
}

// ---------------------------------------------------------------------------------- looking for things

json Study::worklist(const json& params) {
    refresh();
    analyse_all();
    const std::string what = string_or(params, "what", "functions");
    const size_t limit = limit_of(params, 40);
    std::map<uint32_t, std::set<uint32_t>> users;  // of an address, or of the thing it lies in
    for (const auto& [function, a] : analyses_) {
        for (const Reference& r : a.references) {
            const Thing* const t = thing_at(r.to);
            users[t != nullptr ? t->address : r.to].insert(function);
        }
    }
    struct Item {
        int order;
        size_t used;
        json entry;
    };
    std::vector<Item> items;
    const auto bytes_of = [](const Analysis& a) {
        uint32_t bytes = 0;
        for (const decompile::Range& r : a.code) {
            bytes += r.last - r.first + 1;
        }
        return bytes;
    };
    if (what == "functions") {
        for (const auto& [address, a] : analyses_) {
            const std::string key = address_key(address);
            const Fields* const fields = fields_of(Kind::Function, key);
            const auto name = fields != nullptr ? fields->find("name") : Fields::const_iterator{};
            const bool named = fields != nullptr && name != fields->end();
            const bool prototype = fields != nullptr && fields->contains("prototype");
            if (named && prototype && name->second->status == Status::Confirmed) {
                continue;
            }
            json entry = describe(address);
            entry["missing"] = json::array();
            if (!named) {
                entry["missing"].push_back("name");
            } else if (name->second->status == Status::Inferred) {
                entry["missing"].push_back("confirmation");
            }
            if (!prototype) {
                entry["missing"].push_back("prototype");
            }
            const size_t callers = users[address].size();
            entry["called_by"] = callers;
            entry["bytes"] = bytes_of(a);
            if (!runs_.empty()) {
                entry["seen"] = times_seen_at(address);
            }
            items.push_back({!named ? 0 : !prototype ? 1 : 2, callers, std::move(entry)});
        }
    } else if (what == "data") {
        for (const auto& [address, functions] : users) {
            const Thing* const t = thing_at(address);
            if (analyses_.contains(address) || (t != nullptr && t->kind == Kind::Function)) {
                continue;
            }
            const std::string key = t != nullptr ? address_key(t->address) : "";
            const bool named = t != nullptr && !t->name.empty();
            const bool typed = t != nullptr && !value_of(Kind::Data, key, "type").empty();
            if (named && typed) {
                continue;
            }
            json entry = describe(address);
            entry["missing"] = named ? json::array({"type"}) : typed ? json::array({"name"}) : json::array({"name", "type"});
            entry["used_by"] = functions.size();
            items.push_back({named ? 1 : 0, functions.size(), std::move(entry)});
        }
    } else if (what == "never_ran") {
        if (runs_.empty()) {
            bad("what: there are no runs yet, see runs.add");
        }
        for (const auto& [address, a] : analyses_) {
            if (times_seen_at(address) == 0) {
                json entry = describe(address);
                entry["called_by"] = users[address].size();
                entry["bytes"] = bytes_of(a);
                items.push_back({0, users[address].size(), std::move(entry)});
            }
        }
    } else if (what == "problems") {
        const auto lost = lost_jumps();
        for (const auto& [address, a] : analyses_) {
            const auto jumps = lost.find(address);
            if (a.error.empty() && a.warnings.empty() && a.not_found.empty() && jumps == lost.end()) {
                continue;
            }
            json entry = describe(address);
            if (jumps != lost.end()) {
                for (const auto& [from, to] : jumps->second) {
                    entry["seen_to_jump"].push_back({{"from", address_key(from)}, {"to", address_key(to)}});
                }
            }
            if (!a.error.empty()) {
                entry["error"] = a.error;
            }
            if (!a.warnings.empty()) {
                entry["warnings"] = a.warnings;
            }
            if (!a.not_found.empty()) {
                entry["not_found"] = a.not_found;
            }
            items.push_back({a.error.empty() ? 1 : 0, users[address].size(), std::move(entry)});
        }
    } else {
        bad("what: functions, data, problems or never_ran");
    }
    std::ranges::stable_sort(items, [](const Item& a, const Item& b) {
        return std::tuple(a.order, b.used) < std::tuple(b.order, a.used);
    });
    json out{{"what", what}, {"left", items.size()}, {"items", json::array()}};
    for (Item& item : items | std::views::take(limit)) {
        out["items"].push_back(std::move(item.entry));
    }
    return out;
}

json Study::search(const json& params) {
    refresh();
    const std::string query = lower(common::param_string(params, "query"));
    if (query.empty()) {
        bad("query: something to look for");
    }
    const size_t limit = limit_of(params, 50);
    json found = json::array();
    size_t count = 0;
    const auto add = [&](json entry) {
        if (count++ < limit) {
            found.push_back(std::move(entry));
        }
    };
    if (flag(params, "in_c")) {
        analyse_all();
        for (const auto& [address, a] : analyses_) {
            if (!a.error.empty()) {
                continue;
            }
            std::istringstream c(decompile(address).c);
            for (std::string line; std::getline(c, line);) {
                if (lower(line).contains(query)) {
                    json entry = describe(address);
                    entry["line"] = line.substr(std::min(line.find_first_not_of(' '), line.size()));
                    add(std::move(entry));
                }
            }
        }
    } else {
        for (const auto& [place, fields] : index_) {
            json matched = json::object();
            for (const auto& [name, a] : fields) {
                if (lower(a->value).contains(query) || lower(a->evidence).contains(query)) {
                    matched[name] = a->value;
                }
            }
            if (matched.empty() && !lower(place.second).contains(query)) {
                continue;
            }
            json entry{{"kind", annotations::kind_name(place.first)}, {"key", place.second}, {"matched", std::move(matched)}};
            if (const std::string name = value_of(place.first, place.second, "name"); !name.empty()) {
                entry["name"] = name;
            }
            add(std::move(entry));
        }
    }
    return {{"count", count}, {"found", std::move(found)}};
}

json Study::types(const json& params) {
    refresh();
    const std::string only = string_or(params, "name", "");
    json out = json::array();
    for (const auto& [place, fields] : index_) {
        if (place.first != Kind::Type || (!only.empty() && place.second != only)) {
            continue;
        }
        json used = json::array();
        for (const Annotation& a : all_) {
            if (a.key != place.second && (a.field == "type" || a.field == "prototype" || a.field == "definition") &&
                a.value.contains(place.second)) {
                const std::string name = value_of(a.kind, a.key, "name");
                used.push_back(name.empty() ? a.key : name);
            }
        }
        json entry{{"name", place.second}, {"bytes", decompiler_->size_of(place.second)}, {"used_by", std::move(used)}};
        entry["definition"] = value_of(Kind::Type, place.second, "definition");
        if (const std::string comment = value_of(Kind::Type, place.second, "comment"); !comment.empty()) {
            entry["comment"] = comment;
        }
        out.push_back(std::move(entry));
    }
    if (!only.empty() && out.empty()) {
        bad("there is no type \"" + only + "\"");
    }
    return {{"types", std::move(out)}};
}

json Study::xrefs(const json& params) {
    refresh();
    const uint32_t address = address_param(params, "at");
    analyse_all();
    const Thing* const t = thing_at(address);
    const uint32_t first = t != nullptr && t->address == address ? t->address : address;
    const uint32_t size = first == address && t != nullptr && t->address == address ? t->size : 1;
    json out = describe(address);
    out["references"] = json::array();
    const size_t limit = limit_of(params, 200);
    size_t count = 0;
    const auto add = [&](const Reference& r, std::optional<uint32_t> function, json&& more) {
        if (count++ >= limit) {
            return;
        }
        json entry{{"kind", kind_text(r.kind)}, {"from", address_key(r.from)}};
        if (function) {
            entry["function"] = address_key(*function);
            if (const std::string name = name_of(*function); !name.empty()) {
                entry["name"] = name;
            }
        }
        if (r.to != first) {
            entry["to"] = address_key(r.to);
        }
        entry.update(more);
        out["references"].push_back(std::move(entry));
    };
    std::map<Reference, uint64_t> seen;
    for (const auto& [r, times] : runs_.accesses()) {
        if (r.to - first < size) {
            seen.emplace(r, times);
        }
    }
    for (const Runs::Branch& b : runs_.branches()) {
        if (b.way != Runs::Way::Jump && b.to - first < size) {
            seen.emplace(Reference{Reference::Kind::Call, b.from, b.to}, b.count);
        }
    }
    std::set<Reference> in_code;
    for (const auto& [function, a] : analyses_) {
        for (const Reference& r : a.references) {
            if (r.to - first >= size) {
                continue;
            }
            in_code.insert(r);
            json more = json::object();
            if (const auto it = seen.find(r); it != seen.end()) {
                more["seen"] = it->second;
            } else if (!runs_.empty() && r.kind != Reference::Kind::Address) {
                more["seen"] = r.kind == Reference::Kind::Call ? times_seen_at(r.from) : 0;
            }
            add(r, function, std::move(more));
        }
    }
    const Owners known = owners();
    for (const auto& [r, times] : seen) {
        if (!in_code.contains(r)) {
            add(r, owner(known, r.from), {{"seen", times}, {"through", "a pointer"}});
        }
    }
    for (const auto& [move, times] : runs_.moves()) {
        const auto [to, from] = move;
        if (to - first < size) {
            add({Reference::Kind::Write, from, to}, std::nullopt, {{"seen", times}, {"by", "the hardware, copying"}});
        }
        if (from - first < size) {
            add({Reference::Kind::Read, from, to}, std::nullopt, {{"seen", times}, {"by", "the hardware, copying"}});
        }
    }
    out["count"] = count;
    return out;
}

// ---------------------------------------------------------------------------------- files

namespace {
void write_file(const std::string& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    if (!file) {
        throw std::runtime_error("cannot write " + path);
    }
}
}  // namespace

json Study::export_text(const json& params) {
    refresh();
    const std::string path = common::param_string(params, "path");
    write_file(path, annotations::to_text(store_.firmware(), all_));
    return {{"path", path}, {"annotations", all_.size()}};
}

json Study::import_text(const json& params) {
    refresh();
    const std::string path = common::param_string(params, "path");
    const std::string author = common::param_string(params, "author");
    const std::string text = common::read_text_file(path);
    std::vector<Edit> edits = annotations::from_text(text, store_.firmware());
    for (Edit& e : edits) {
        e.replace_confirmed = flag(params, "replace_confirmed");
    }
    return applied(store_.apply(edits, author, string_or(params, "reason", "import of " + path),
                                [this](const Annotations& a) { return check(a); }));
}

json Study::source() const {
    const auto range = [](const decompile::Range& r) { return json::array({r.first, r.last}); };
    std::vector<std::string> wanted;  // types, and then what those are made of

    json data = json::array();
    for (const auto& [address, t] : things_) {
        if (t.kind != Kind::Data) {
            continue;
        }
        const std::string key = address_key(address);
        std::string type = value_of(Kind::Data, key, "type");
        if (t.name.empty() && type.empty()) {
            continue;
        }
        if (type.empty()) {
            type = !t.type.empty() ? std::string(t.type) : "undefined" + std::to_string(program_.language().int_size);
        }
        data.push_back({address, t.name.empty() ? "DAT_" + key : t.name, type});
        wanted.push_back(type);
    }

    json functions = json::array();
    for (const auto& [address, a] : analyses_) {
        if (!a.error.empty()) {
            continue;
        }
        const decompile::Function f = decompiler_->decompile(address);
        // It starts with empty lines, and its lines count from there.
        const size_t skipped = std::min(f.c.find_first_not_of('\n'), f.c.size());
        json statements = json::array();
        for (const decompile::Statement& s : f.statements) {
            statements.push_back({s.code.first, s.code.last, s.line - uint32_t(skipped), s.start});
        }
        json variables = json::array();
        for (const decompile::Local& l : f.locals) {
            json holders = json::array();
            for (const decompile::Holder& h : l.holders) {
                json holder{{"code", json::array()}};
                std::ranges::transform(h.code, std::back_inserter(holder["code"]), range);
                if (h.stack.empty()) {
                    holder["registers"] = h.registers;
                } else {
                    holder["stack"] = h.stack;
                    holder["offset"] = h.offset;
                }
                holders.push_back(std::move(holder));
            }
            variables.push_back({{"name", l.name}, {"type", l.type}, {"parameter", l.parameter}, {"holders", std::move(holders)}});
            wanted.push_back(l.type);
        }
        json code = json::array();
        std::ranges::transform(f.code, std::back_inserter(code), range);
        const std::string name = value_of(Kind::Function, address_key(address), "name");
        std::string c = f.c.substr(skipped);
        c.resize(c.find_last_not_of('\n') + 1);
        functions.push_back({{"address", address}, {"name", name.empty() ? std::format("func_0x{:08x}", address) : name},
                             {"c", std::move(c)}, {"code", std::move(code)}, {"statements", std::move(statements)}, {"variables", std::move(variables)}});
    }

    json types = json::object();
    while (!wanted.empty()) {
        const std::string name = std::move(wanted.back());
        wanted.pop_back();
        if (types.contains(name)) {
            continue;
        }
        decompile::Type t;
        try {
            t = decompiler_->describe(name);
        } catch (const std::runtime_error&) {
            continue;  // so many bytes of nothing that has a name; the debugger says that it does not know it
        }
        json& type = types[name] = {{"kind", kind_text(t.kind)}, {"size", t.size}};
        if (!t.of.empty()) {
            type["of"] = t.of;
            wanted.push_back(t.of);
        }
        if (t.kind == decompile::Type::Kind::Array) {
            type["count"] = t.count;
        }
        for (const decompile::Type::Member& m : t.members) {
            type["members"].push_back({m.name, m.type, m.offset});
            wanted.push_back(m.type);
        }
        for (const auto& [value_name, value] : t.values) {
            type["values"].push_back(json::array({value_name, value}));
        }
    }
    return {{"firmware", store_.firmware().hash}, {"data", std::move(data)}, {"functions", std::move(functions)},
            {"types", std::move(types)}};
}

json Study::symbols(const json& params) {
    refresh();
    analyse_all();
    const std::string path = common::param_string(params, "path");
    json list = json::array();
    for (const auto& [address, t] : things_) {
        if (t.name.empty()) {
            continue;
        }
        uint32_t size = t.size;
        if (t.kind == Kind::Function) {
            // its first stretch: a function's later blocks may lie behind another function
            const auto next = things_.upper_bound(address);
            for (const decompile::Range& r : analyse(address).code) {
                if (r.first >= address && (next == things_.end() || r.first < next->first)) {
                    size = std::max(size, r.last + 1 - address);
                }
            }
        }
        list.push_back({{"name", t.name}, {"address", address}, {"size", size},
                        {"kind", t.kind == Kind::Function ? "function" : "data"},
                        {"comment", value_of(t.kind, address_key(address), "comment")}});
    }
    const size_t count = list.size();
    json out = source();
    const size_t functions = out["functions"].size();
    out["symbols"] = std::move(list);
    write_file(path, out.dump() + "\n");
    return {{"path", path}, {"symbols", count}, {"functions", functions}};
}

}  // namespace sim::study
