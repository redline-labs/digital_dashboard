#include "common/debug/source.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <ranges>
#include <stdexcept>

#include "common/debug/target.h"

namespace sim::common {

namespace {

using json = nlohmann::json;

constexpr auto kKinds = std::to_array<std::pair<std::string_view, Source::Kind>>({
    {"unknown", Source::Kind::Unknown}, {"void", Source::Kind::Void},         {"bool", Source::Kind::Bool},
    {"signed", Source::Kind::Signed},   {"unsigned", Source::Kind::Unsigned}, {"float", Source::Kind::Float},
    {"enum", Source::Kind::Enum},       {"pointer", Source::Kind::Pointer},   {"array", Source::Kind::Array},
    {"struct", Source::Kind::Struct},   {"union", Source::Kind::Union},       {"code", Source::Kind::Code},
});

Source::Span span_of(const json& j) {
    return {j.at(0).get<uint64_t>(), j.at(1).get<uint64_t>()};
}
bool contains(const std::vector<Source::Span>& spans, uint64_t at) {
    return std::ranges::any_of(spans, [at](const Source::Span& s) { return s.first <= at && at <= s.last; });
}

uint64_t whole(const DebugTarget& t, const uint8_t* bytes, size_t size) {
    uint64_t v = 0;
    for (size_t k = 0; k < size; k++) {
        v = v << 8 | bytes[t.little_endian() ? size - 1 - k : k];
    }
    return v;
}
int64_t extended(uint64_t v, size_t size) {
    const unsigned shift = unsigned(64 - 8 * size);
    return std::bit_cast<int64_t>(v << shift) >> shift;
}
std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

// The parts of a name: "a", ".b", "->c", "[3]", with one "*" in front if it has one. None if it is not such a name.
struct Name {
    bool points = false;
    std::string base;
    struct Step {
        bool arrow = false;
        std::string member;  // empty: an index
        uint64_t index = 0;
    };
    std::vector<Step> steps;
};
std::optional<Name> parse(std::string_view text) {
    Name out;
    if (text.starts_with('*')) {
        out.points = true;
        text.remove_prefix(1);
    }
    const auto word = [&text] {
        size_t n = 0;
        while (n < text.size() && (std::isalnum(static_cast<unsigned char>(text[n])) != 0 || text[n] == '_')) {
            n++;
        }
        const std::string w(text.substr(0, n));
        text.remove_prefix(n);
        return w;
    };
    out.base = word();
    if (out.base.empty() || std::isdigit(static_cast<unsigned char>(out.base[0])) != 0) {
        return std::nullopt;
    }
    while (!text.empty()) {
        Name::Step step;
        if (text.starts_with('[')) {
            text.remove_prefix(1);
            const std::string digits = word();
            if (digits.empty() || digits.size() > 9 || !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; }) ||
                !text.starts_with(']')) {
                return std::nullopt;
            }
            text.remove_prefix(1);
            step.index = std::stoull(digits);
        } else {
            step.arrow = text.starts_with("->");
            if (!step.arrow && !text.starts_with('.')) {
                return std::nullopt;
            }
            text.remove_prefix(step.arrow ? 2 : 1);
            step.member = word();
            if (step.member.empty()) {
                return std::nullopt;
            }
        }
        out.steps.push_back(std::move(step));
    }
    return out;
}

constexpr uint32_t kMostBytes = 4096;  // of one value

}  // namespace

// ---------------------------------------------------------------------------------- the file

Source Source::load(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        throw std::runtime_error(path + ": cannot read it");
    }
    Source out;
    try {
        const json j = json::parse(in);
        if (!j.contains("functions")) {
            return out;
        }
        out.firmware_ = j.value("firmware", "");
        for (const auto& [name, t] : j.at("types").items()) {
            Type type;
            const auto kind = std::ranges::find(kKinds, t.at("kind").get<std::string>(), [](const auto& k) { return k.first; });
            type.kind = kind != kKinds.end() ? kind->second : Kind::Unknown;
            type.size = t.at("size").get<uint32_t>();
            type.of = t.value("of", "");
            type.count = t.value("count", 0u);
            for (const json& m : t.value("members", json::array())) {
                type.members.push_back({m.at(0).get<std::string>(), m.at(1).get<std::string>(), m.at(2).get<uint32_t>()});
            }
            for (const json& v : t.value("values", json::array())) {
                type.values.emplace_back(v.at(0).get<std::string>(), v.at(1).get<uint64_t>());
            }
            out.types_.emplace(name, std::move(type));
        }
        for (const json& d : j.at("data")) {
            out.data_[d.at(1).get<std::string>()] = {d.at(0).get<uint64_t>(), d.at(2).get<std::string>()};
        }
        for (const json& f : j.at("functions")) {
            Function function;
            function.address = f.at("address").get<uint64_t>();
            function.name = f.at("name").get<std::string>();
            std::ranges::transform(f.at("code"), std::back_inserter(function.code), span_of);
            for (const auto line : std::views::split(f.at("c").get_ref<const std::string&>(), '\n')) {
                function.lines.emplace_back(line.begin(), line.end());
            }
            for (const json& s : f.at("statements")) {
                const Statement statement{span_of(s), s.at(2).get<uint32_t>(), s.at(3).get<bool>()};
                if (statement.line == 0 || statement.line > function.lines.size()) {
                    throw std::runtime_error(function.name + " has no line " + std::to_string(statement.line));
                }
                function.statements.push_back(statement);
            }
            for (const json& v : f.at("variables")) {
                Variable variable{v.at("name").get<std::string>(), v.at("type").get<std::string>(), v.value("parameter", false), {}};
                for (const json& h : v.at("holders")) {
                    Holder holder;
                    std::ranges::transform(h.at("code"), std::back_inserter(holder.code), span_of);
                    holder.registers = h.value("registers", std::vector<std::string>{});
                    holder.stack = h.value("stack", "");
                    holder.offset = h.value("offset", int64_t{0});
                    if (holder.registers.empty() == holder.stack.empty()) {
                        throw std::runtime_error(function.name + ": " + variable.name + " is in neither registers nor the stack, or in both");
                    }
                    variable.holders.push_back(std::move(holder));
                }
                function.variables.push_back(std::move(variable));
            }
            out.functions_[function.address] = std::move(function);
        }
    } catch (const std::exception& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
    for (const auto& [address, f] : out.functions_) {
        for (const Span& s : f.code) {
            out.code_[s.first] = {&f, s.last};
        }
        for (size_t k = 0; k < f.statements.size(); k++) {
            out.statements_[f.statements[k].code.first] = {&f, k};
        }
    }
    return out;
}

const Source::Function* Source::find(std::string_view name) const {
    const auto it = std::ranges::find(functions_, name, [](const auto& f) -> std::string_view { return f.second.name; });
    return it != functions_.end() ? &it->second : nullptr;
}

std::optional<Source::Place> Source::place(uint64_t pc) const {
    auto it = statements_.upper_bound(pc);
    if (it == statements_.begin()) {
        return std::nullopt;
    }
    const auto& [function, index] = (--it)->second;
    const Statement& statement = function->statements[index];
    return pc <= statement.code.last ? std::optional(Place{function, &statement}) : std::nullopt;
}

const Source::Function* Source::function_at(uint64_t pc) const {
    if (const auto here = place(pc)) {
        return here->function;
    }
    auto it = code_.upper_bound(pc);
    if (it == code_.begin()) {
        return nullptr;
    }
    const auto& [function, last] = (--it)->second;
    return pc <= last ? function : nullptr;
}

std::string Source::where(uint64_t pc) const {
    const auto here = place(pc);
    if (here) {
        return here->function->name + ":" + std::to_string(here->statement->line);
    }
    const Function* const f = function_at(pc);
    return f != nullptr ? f->name : "";
}

std::string Source::name_of(uint64_t address) const {
    if (const auto f = functions_.find(address); f != functions_.end()) {
        return f->second.name;
    }
    const auto d = std::ranges::find(data_, address, [](const auto& entry) { return entry.second.address; });
    return d != data_.end() ? d->first : "";
}

bool Source::has_variable(const Function& function, const std::string& name) {
    const auto parsed = parse(name);
    return parsed && std::ranges::contains(function.variables, parsed->base, &Variable::name);
}

std::vector<uint64_t> Source::stops(const Function& function, uint32_t& line) const {
    uint32_t found = 0;
    for (const Statement& s : function.statements) {
        if (s.start && s.line >= line && (found == 0 || s.line < found)) {
            found = s.line;
        }
    }
    std::vector<uint64_t> out;
    for (const Statement& s : function.statements) {
        if (found != 0 && s.start && s.line == found) {
            out.push_back(s.code.first);
        }
    }
    line = found != 0 ? found : line;
    return out;
}

// ---------------------------------------------------------------------------------- values

const Source::Type* Source::type(const std::string& name) const {
    const auto it = types_.find(name);
    return it != types_.end() ? &it->second : nullptr;
}

std::optional<Source::Value> Source::local(DebugTarget& target, const Function& function, const Variable& v,
                                           std::string& error) const {
    const uint64_t pc = target.pc();
    const Type* const t = type(v.type);
    if (t == nullptr || t->size == 0) {
        error = v.name + ": its type is not known";
        return std::nullopt;
    }
    for (const Holder& h : v.holders) {
        if (!contains(h.code, pc)) {
            continue;
        }
        Value out{v.type, std::nullopt, {}};
        if (!h.stack.empty()) {
            const auto base = target.read_register(lower(h.stack));
            if (!base) {
                continue;
            }
            out.address = target.data_address(uint64_t(int64_t(*base) + h.offset));
            out.bytes.resize(t->size);
            if (target.peek(*out.address, out.bytes.data(), out.bytes.size())) {
                return out;
            }
            continue;
        }
        // the parts are equal, and the first is the low one
        const size_t part = t->size / h.registers.size();
        if (part == 0 || part > sizeof(uint64_t)) {
            continue;
        }
        for (const std::string& name : h.registers) {
            const auto value = target.read_register(lower(name));
            if (!value) {
                out.bytes.clear();
                break;
            }
            for (size_t k = 0; k < part; k++) {
                out.bytes.push_back(uint8_t(*value >> (8 * k)));
            }
        }
        if (out.bytes.size() == t->size) {
            if (!target.little_endian()) {
                std::ranges::reverse(out.bytes);
            }
            return out;
        }
    }
    error = v.name + ": nothing holds it at this place in " + function.name;
    return std::nullopt;
}

std::optional<Source::Value> Source::evaluate(DebugTarget& target, const std::string& name, std::string& error) const {
    const auto parsed = parse(name);
    if (!parsed) {
        return std::nullopt;
    }
    std::optional<Value> at;
    const Function* const function = function_at(target.pc());
    const auto variable = function != nullptr ? std::ranges::find(function->variables, parsed->base, &Variable::name)
                                              : std::vector<Variable>::const_iterator{};
    if (function != nullptr && variable != function->variables.end()) {
        at = local(target, *function, *variable, error);
        if (!at) {
            return std::nullopt;
        }
    } else if (const auto global = data_.find(parsed->base); global != data_.end() && type(global->second.type) != nullptr) {
        at = Value{global->second.type, global->second.address, {}};
    } else {
        return std::nullopt;
    }

    const auto fail = [&](const std::string& why) {
        error = name + ": " + why;
        return std::nullopt;
    };
    const auto load = [&](Value& v) {
        if (v.address && v.bytes.empty()) {
            const Type* const t = type(v.type);
            if (t == nullptr || t->size == 0 || t->size > kMostBytes) {
                return false;
            }
            v.bytes.resize(t->size);
            return target.peek(*v.address, v.bytes.data(), v.bytes.size());
        }
        return true;
    };
    // what is `offset` into it, as `part`
    const auto into = [&](const std::string& part, uint64_t offset) -> bool {
        const Type* const t = type(part);
        if (t == nullptr) {
            return false;
        }
        if (at->address) {
            at = Value{part, *at->address + offset, {}};
            return true;
        }
        if (offset + t->size > at->bytes.size()) {
            return false;
        }
        const auto first = at->bytes.begin() + ptrdiff_t(offset);
        at = Value{part, std::nullopt, {first, first + ptrdiff_t(t->size)}};
        return true;
    };
    const auto follow = [&](uint64_t index) -> bool {
        const Type* const t = type(at->type);
        if (t == nullptr || t->kind != Kind::Pointer || !load(*at)) {
            return false;
        }
        const Type* const to = type(t->of);
        if (to == nullptr || to->size == 0) {
            return false;
        }
        at = Value{t->of, target.pointed_to(whole(target, at->bytes.data(), at->bytes.size()), at->bytes.size()) + index * to->size, {}};
        return true;
    };
    for (const Name::Step& step : parsed->steps) {
        const Type* t = type(at->type);
        if (step.member.empty()) {
            if (t != nullptr && t->kind == Kind::Array) {
                if (step.index >= t->count) {
                    return fail("it has " + std::to_string(t->count) + " elements");
                }
                const Type* const element = type(t->of);
                if (element == nullptr || !into(t->of, step.index * element->size)) {
                    return fail("its elements' type is not known");
                }
            } else if (!follow(step.index)) {
                return fail("[] is for an array or a pointer");
            }
            continue;
        }
        if (step.arrow && !follow(0)) {
            return fail("-> is for a pointer");
        }
        t = type(at->type);
        const auto member = t != nullptr ? std::ranges::find(t->members, step.member, &Member::name) : std::vector<Member>::const_iterator{};
        if (t == nullptr || member == t->members.end()) {
            return fail(at->type + " has no member " + step.member);
        }
        const std::string part = member->type;
        if (!into(part, member->offset)) {
            return fail(step.member + ": its type is not known");
        }
    }
    if (parsed->points && !follow(0)) {
        return fail("* is for a pointer");
    }
    if (!load(*at)) {
        return fail("it cannot be read");
    }
    return at;
}

std::optional<double> Source::number(const DebugTarget& target, const Value& value) const {
    const Type* const t = type(value.type);
    if (t == nullptr || t->size == 0 || t->size > 8 || value.bytes.size() != t->size) {
        return std::nullopt;
    }
    const uint64_t raw = whole(target, value.bytes.data(), value.bytes.size());
    switch (t->kind) {
        case Kind::Unknown:
        case Kind::Bool:
        case Kind::Unsigned:
        case Kind::Enum:
        case Kind::Pointer:
            return double(raw);
        case Kind::Signed:
            return double(extended(raw, t->size));
        case Kind::Float:
            return t->size == 4 ? std::optional(double(std::bit_cast<float>(uint32_t(raw)))) : std::nullopt;
        case Kind::Void:
        case Kind::Array:
        case Kind::Struct:
        case Kind::Union:
        case Kind::Code:
            break;
    }
    return std::nullopt;
}

std::optional<std::vector<uint8_t>> Source::bytes_of(const DebugTarget& target, const std::string& name, double number) const {
    const Type* const t = type(name);
    if (t == nullptr || t->size == 0 || t->size > 4) {
        return std::nullopt;
    }
    uint64_t raw = 0;
    const double span = std::ldexp(1.0, int(8 * t->size));
    switch (t->kind) {
        case Kind::Signed:
            if (!(number >= -span / 2 && number < span / 2)) {
                return std::nullopt;
            }
            raw = std::bit_cast<uint64_t>(int64_t(number));
            break;
        case Kind::Float:
            raw = std::bit_cast<uint32_t>(float(number));
            break;
        case Kind::Unknown:
        case Kind::Bool:
        case Kind::Unsigned:
        case Kind::Enum:
        case Kind::Pointer:
            if (!(number >= 0 && number < span)) {
                return std::nullopt;
            }
            raw = uint64_t(number);
            break;
        case Kind::Void:
        case Kind::Array:
        case Kind::Struct:
        case Kind::Union:
        case Kind::Code:
            return std::nullopt;
    }
    std::vector<uint8_t> out(t->size);
    for (size_t k = 0; k < out.size(); k++) {
        out[target.little_endian() ? k : out.size() - 1 - k] = uint8_t(raw >> (8 * k));
    }
    return out;
}

json Source::show(DebugTarget& target, const std::string& name, const uint8_t* bytes, size_t& left) const {
    const Type* const t = type(name);
    if (t == nullptr || left == 0) {
        return "...";
    }
    left--;
    switch (t->kind) {
        case Kind::Struct:
        case Kind::Union: {
            json out = json::object();
            for (const Member& m : t->members) {
                out[m.name] = show(target, m.type, bytes + m.offset, left);
            }
            return out;
        }
        case Kind::Array: {
            json out = json::array();
            const Type* const element = type(t->of);
            for (uint32_t k = 0; element != nullptr && k < t->count; k++) {
                if (left == 0) {
                    out.push_back("...");
                    break;
                }
                out.push_back(show(target, t->of, bytes + size_t(k) * element->size, left));
            }
            return out;
        }
        case Kind::Enum: {
            const uint64_t raw = whole(target, bytes, t->size);
            std::string text;
            uint64_t rest = raw;
            for (const auto& [value_name, value] : t->values) {
                if (value == raw) {
                    return value_name;
                }
                if (std::has_single_bit(value) && (raw & value) != 0) {
                    text += (text.empty() ? "" : "|") + value_name;
                    rest &= ~value;
                }
            }
            const bool bits = std::ranges::all_of(t->values, [](const auto& v) { return v.second == 0 || std::has_single_bit(v.second); });
            if (!bits || text.empty()) {
                return raw;
            }
            char more[24] = "";
            if (rest != 0) {
                std::snprintf(more, sizeof more, "|0x%llx", static_cast<unsigned long long>(rest));
            }
            return text + more;
        }
        case Kind::Pointer: {
            const uint64_t raw = whole(target, bytes, t->size);
            if (raw == 0) {
                return "0";
            }
            const uint64_t to = target.pointed_to(raw, t->size);
            char text[24];
            std::snprintf(text, sizeof text, "0x%0*llX", target.address_digits(), static_cast<unsigned long long>(to));
            std::string known = target.symbols().describe(to, target.address_digits());
            if (known.starts_with('$')) {
                known = name_of(to);
            }
            return known.empty() ? std::string(text) : std::string(text) + " " + known;
        }
        case Kind::Unknown:
        case Kind::Bool:
        case Kind::Signed:
        case Kind::Unsigned:
        case Kind::Float:
        case Kind::Void:
        case Kind::Code:
            break;
    }
    const Value one{name, std::nullopt, {bytes, bytes + t->size}};
    const auto v = number(target, one);
    if (!v) {
        return nullptr;
    }
    if (t->kind == Kind::Bool) {
        return *v != 0;
    }
    if (t->kind == Kind::Float) {
        return std::isfinite(*v) ? json(*v) : json(std::isnan(*v) ? "nan" : *v > 0 ? "inf" : "-inf");
    }
    return t->kind == Kind::Signed ? json(int64_t(*v)) : json(whole(target, bytes, t->size));
}

json Source::show(DebugTarget& target, const Value& value) const {
    size_t left = 512;
    return show(target, value.type, value.bytes.data(), left);
}

json Source::variables(DebugTarget& target) const {
    json out = json::object();
    const Function* const f = function_at(target.pc());
    if (f == nullptr) {
        return out;
    }
    for (const Variable& v : f->variables) {
        std::string error;
        json entry{{"type", v.type}};
        if (v.parameter) {
            entry["parameter"] = true;
        }
        if (const auto value = local(target, *f, v, error)) {
            entry["value"] = show(target, *value);
        } else {
            entry["unavailable"] = "nothing holds it here";
        }
        out[v.name] = std::move(entry);
    }
    return out;
}

}  // namespace sim::common
