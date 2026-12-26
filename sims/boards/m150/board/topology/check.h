// The rules a topology is held to, at compile time (m150.cpp): every name one table uses is in another. A misspelt one
// would leave a stub with nothing behind it.
#pragma once

#include <algorithm>
#include <span>
#include <string_view>
#include <vector>

#include "m150/board/topology/topology.h"

namespace sim::m150::topology {

// The ids of some rows, to look others up in: sorted, because a search per name would take a compiler too many steps.
class Names {
   public:
    template <class Row>
    constexpr explicit Names(std::span<const Row> rows, std::string_view Row::*name = &Row::id) {
        for (const Row& row : rows) {
            names_.push_back(row.*name);
        }
        std::ranges::sort(names_);
    }
    constexpr bool has(std::string_view name) const {
        return !name.empty() && std::ranges::binary_search(names_, name);
    }
    constexpr bool are_unique() const {
        return std::ranges::adjacent_find(names_) == names_.end();
    }

   private:
    std::vector<std::string_view> names_;
};

constexpr bool ios_resolve(const Topology& t) {
    const Names ios(t.board.ios);
    const Names types(t.io_types);
    const Names connectors(t.board.connectors);
    return ios.are_unique() && types.are_unique() && connectors.are_unique() &&
           std::ranges::all_of(t.board.ios, [&](const Io& io) {
               return !io.id.empty() && types.has(io.io_type) &&
                      std::ranges::all_of(io.pins, [&](const Pin& p) { return connectors.has(p.connector) && p.position > 0; }) &&
                      std::ranges::all_of(io.parts, [&](const SubIo& part) { return ios.has(part.io); });
           });
}

constexpr bool has_method(const Topology& t, const MethodRef& ref) {
    return std::ranges::any_of(t.features, [&](const FeatureDef& def) {
        return def.feature == ref.feature && std::ranges::find(def.methods, ref.method, &Method::id) != def.methods.end();
    });
}

constexpr bool devices_resolve(const Topology& t) {
    const Names ios(t.board.ios);
    const Names groups(t.board.ios, &Io::group);
    const Names types(t.device_types);
    return types.are_unique() && std::ranges::all_of(t.board.devices, [&](const Device& d) {
        return types.has(d.device_type) && std::ranges::all_of(d.groups, [&](const DeviceGroup& g) {
            return std::ranges::all_of(g.modes, [&](const MethodRef& mode) { return has_method(t, mode); }) &&
                   std::ranges::all_of(g.channels, [&](const DeviceChannel& c) {
                       return c.index >= 0 && (ios.has(c.io) || groups.has(c.io));
                   });
        });
    });
}

constexpr bool functions_are_sound(const Topology& t) {
    std::vector<int> numbers;
    for (const FeatureDef& def : t.features) {
        for (const Method& m : def.methods) {
            const auto has_property = [&](std::string_view id) {
                return std::ranges::find(m.properties, id, &Property::id) != m.properties.end() ||
                       std::ranges::find(def.properties, id, &Property::id) != def.properties.end();
            };
            if (m.feature != def.feature) {
                return false;
            }
            for (const Function& f : m.functions) {
                // every hardware function is numbered, by the low byte of the command word
                const bool known = f.code == "usr" || (f.code == "dev" && f.index != kNoIndex);
                if (!known || (f.index != kNoIndex && (f.index < 0 || f.index > 0xFF))) {
                    return false;
                }
                if (f.index != kNoIndex) {
                    numbers.push_back(f.index);
                }
                if (!std::ranges::all_of(f.arguments, [&](const Argument& a) {
                        return (a.type == "value" || a.type == "out") && has_property(a.property);
                    })) {
                    return false;
                }
                if (f.return_type == "property" && !has_property(f.return_property)) {
                    return false;
                }
            }
        }
    }
    std::ranges::sort(numbers);
    return std::ranges::adjacent_find(numbers) == numbers.end();
}

// ecu/thread.h: TRIGGER_1S is bit 0 ... TRIGGER_1MS is bit 9, slowest first
constexpr bool events_are_the_trigger_bits(const Topology& t) {
    int bit = 0;
    double slower = 0;
    for (const Event& e : t.board.events) {
        if (e.index != bit || e.period_s <= 0 || (bit > 0 && e.period_s >= slower)) {
            return false;
        }
        slower = e.period_s;
        bit++;
    }
    return bit > 0;
}

}  // namespace sim::m150::topology
