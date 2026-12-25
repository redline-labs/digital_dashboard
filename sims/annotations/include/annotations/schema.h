// What can be said about a firmware: the kinds of thing, the fields each has, and what a value has to look like.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace sim::annotations {

enum class Kind : uint8_t {
    Function,  // key: its address
    Data,      // key: its address
    Type,      // key: its name
    Local,     // key: FUNCTION/PLACE, a variable of a function where the decompiler keeps it
    Comment,   // key: FUNCTION/ADDRESS, at an instruction
    Switch,    // key: FUNCTION/ADDRESS, of a jump whose table the decompiler cannot find
};

enum class Status : uint8_t { Inferred, Confirmed };

enum class Value : uint8_t { Identifier, Text, Flag, Addresses };

struct Field {
    Kind kind;
    std::string_view name;
    Value value;
};

struct KindName {
    Kind kind;
    std::string_view name;
};
inline constexpr std::array kKinds{
    KindName{Kind::Function, "function"}, KindName{Kind::Data, "data"},       KindName{Kind::Type, "type"},
    KindName{Kind::Local, "local"},       KindName{Kind::Comment, "comment"}, KindName{Kind::Switch, "switch"},
};

inline constexpr std::array kFields{
    Field{Kind::Function, "name", Value::Identifier},
    Field{Kind::Function, "prototype", Value::Text},  // C, with or without the name
    Field{Kind::Function, "comment", Value::Text},
    Field{Kind::Data, "name", Value::Identifier},
    Field{Kind::Data, "type", Value::Text},  // C: "uint16_t[12]"
    Field{Kind::Data, "comment", Value::Text},
    Field{Kind::Data, "volatile", Value::Flag},  // something other than this code changes it
    Field{Kind::Type, "definition", Value::Text},  // C: "struct x { ... };"
    Field{Kind::Type, "comment", Value::Text},
    Field{Kind::Local, "name", Value::Identifier},
    Field{Kind::Local, "type", Value::Text},
    Field{Kind::Comment, "text", Value::Text},
    Field{Kind::Switch, "targets", Value::Addresses},  // "C046BA,C046BC"
};

constexpr std::string_view kind_name(Kind kind) {
    return std::ranges::find(kKinds, kind, &KindName::kind)->name;
}
constexpr std::optional<Kind> parse_kind(std::string_view text) {
    const auto* const it = std::ranges::find(kKinds, text, &KindName::name);
    return it != kKinds.end() ? std::optional(it->kind) : std::nullopt;
}
constexpr std::string_view status_name(Status status) {
    return status == Status::Confirmed ? "confirmed" : "inferred";
}
constexpr std::optional<Status> parse_status(std::string_view text) {
    return text == "confirmed"  ? std::optional(Status::Confirmed)
           : text == "inferred" ? std::optional(Status::Inferred)
                                : std::nullopt;
}
constexpr const Field* find_field(Kind kind, std::string_view name) {
    const auto* const it =
        std::ranges::find_if(kFields, [&](const Field& f) { return f.kind == kind && f.name == name; });
    return it != kFields.end() ? it : nullptr;
}

constexpr bool is_identifier(std::string_view s) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    return !s.empty() && letter(s.front()) &&
           std::ranges::all_of(s, [&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
}

// An address as keys have it: six digits of hex at least, in capitals. One spelling, so that one place is one key.
inline std::string address_key(uint32_t address) {
    std::array<char, 9> text{};
    std::snprintf(text.data(), text.size(), "%06X", address);
    return text.data();
}
constexpr std::optional<uint32_t> parse_address(std::string_view s) {
    if (s.starts_with("0x") || s.starts_with("0X")) {
        s.remove_prefix(2);
    }
    if (s.empty() || s.size() > 8) {
        return std::nullopt;
    }
    uint32_t v = 0;
    for (const char c : s) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0) {
            return std::nullopt;
        }
        v = v << 4 | uint32_t(digit);
    }
    return v;
}

// What is wrong with a value for a field, or "".
constexpr std::string_view value_problem(const Field& field, std::string_view value) {
    switch (field.value) {
        case Value::Identifier: return is_identifier(value) ? "" : "not a C identifier";
        case Value::Text: return value.empty() ? "empty; to remove it, give null" : "";
        case Value::Flag: return value == "true" ? "" : "\"true\", or null to remove it";
        case Value::Addresses: {
            while (true) {
                const size_t comma = value.find(',');
                if (!parse_address(value.substr(0, comma))) {
                    return "addresses in hex, separated by commas";
                }
                if (comma == std::string_view::npos) {
                    return "";
                }
                value.remove_prefix(comma + 1);
            }
        }
    }
    return "";
}

static_assert(std::ranges::all_of(kKinds, [](const KindName& k) {
    return parse_kind(k.name) == k.kind && std::ranges::count(kFields, k.kind, &Field::kind) > 0;
}));
static_assert(parse_address("c046ba") == 0xC046BA && parse_address("0xFD08") == 0xFD08);
static_assert(!parse_address("") && !parse_address("0x") && !parse_address("FD08h") && !parse_address("123456789"));
static_assert(is_identifier("_a1") && !is_identifier("1a") && !is_identifier("") && !is_identifier("a-b"));
static_assert(value_problem(*find_field(Kind::Switch, "targets"), "C0,C1").empty());
static_assert(!value_problem(*find_field(Kind::Switch, "targets"), "C0,").empty());

}  // namespace sim::annotations
