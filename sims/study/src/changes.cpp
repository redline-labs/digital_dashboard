#include <algorithm>
#include <functional>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "study/analysis.h"

namespace sim::study {

namespace {

using annotations::Annotation;
using annotations::Kind;
using Fields = std::map<std::string_view, std::string_view>;
using Things = std::map<std::pair<Kind, std::string_view>, Fields>;

Things things_of(std::span<const Annotation> all) {
    Things out;
    for (const Annotation& a : all) {
        out[{a.kind, a.key}][a.field] = a.value;
    }
    return out;
}

std::string_view field(const Fields& fields, std::string_view name) {
    const auto it = fields.find(name);
    return it != fields.end() ? it->second : std::string_view();
}

// The words of a declaration that `f` says yes to, if any does
bool any_word(std::string_view text, const std::function<bool(std::string_view)>& f) {
    const auto in_word = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    while (!text.empty()) {
        const auto end = size_t(std::ranges::find_if_not(text, in_word) - text.begin());
        if (end != 0 && f(text.substr(0, end))) {
            return true;
        }
        text.remove_prefix(std::max<size_t>(end, 1));
    }
    return false;
}

uint32_t address_of(std::string_view key) {
    const auto address = annotations::parse_address(std::string(key.substr(0, key.find('/'))));
    if (!address) {
        throw std::runtime_error("\"" + std::string(key) + "\" does not start with an address");
    }
    return *address;
}

}  // namespace

Changes changes_between(std::span<const Annotation> before, std::span<const Annotation> after) {
    const Things was = things_of(before);
    const Things is = things_of(after);

    // Types that are not what they were, and those made of them
    std::set<std::string_view> types;
    std::map<std::string_view, std::string_view> definitions;
    static const Fields kNothing;
    const auto each_pair = [&](const std::function<void(Kind, std::string_view key, const Fields&, const Fields&)>& f) {
        for (const auto& [place, fields] : was) {
            const auto it = is.find(place);
            f(place.first, place.second, fields, it != is.end() ? it->second : kNothing);
        }
        for (const auto& [place, fields] : is) {
            if (!was.contains(place)) {
                f(place.first, place.second, kNothing, fields);
            }
        }
    };
    each_pair([&](Kind kind, std::string_view key, const Fields& a, const Fields& b) {
        if (kind == Kind::Type) {
            definitions.emplace(key, field(b, "definition"));
            if (field(a, "definition") != field(b, "definition")) {
                types.insert(key);
            }
        }
    });
    const auto is_of_one = [&](std::string_view text) {
        return !types.empty() && any_word(text, [&](std::string_view word) { return types.contains(word); });
    };
    for (size_t known = 0; known != types.size();) {
        known = types.size();
        for (const auto& [name, definition] : definitions) {
            if (!types.contains(name) && is_of_one(definition)) {
                types.insert(name);
            }
        }
    }

    Changes out;
    each_pair([&](Kind kind, std::string_view key, const Fields& a, const Fields& b) {
        const auto differs = [&](std::string_view name) {
            return field(a, name) != field(b, name) || is_of_one(field(b, name));
        };
        switch (kind) {
            case Kind::Function:
                if (a.empty() != b.empty()) {
                    out.entries.insert(address_of(key));
                }
                if (differs("prototype")) {
                    out.prototypes.insert(address_of(key));
                }
                break;
            case Kind::Data: {
                // one with only a comment is not declared
                const auto declared = [](const Fields& f) { return f.contains("name") || f.contains("type"); };
                const bool other_type = declared(a) != declared(b) || differs("type");
                if (other_type) {
                    out.data.insert(address_of(key));
                }
                out.volatiles |= a.contains("volatile") != b.contains("volatile") ||
                                 (other_type && a.contains("volatile"));
                break;
            }
            case Kind::Local:
                if (field(a, "name") != field(b, "name") || a.empty() != b.empty() || differs("type")) {
                    out.functions.insert(address_of(key));
                }
                break;
            case Kind::Switch:
                if (field(a, "targets") != field(b, "targets")) {
                    out.functions.insert(address_of(key));
                }
                break;
            case Kind::Comment:
            case Kind::Type:
                break;
        }
    });
    return out;
}

}  // namespace sim::study
