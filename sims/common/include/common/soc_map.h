// A SoC's address map and interrupt wiring as constexpr tables, and the checks that they are right.
//
// A SoC wires itself from its tables, so an address or a source is written once, and says beside them:
//
//   static_assert(are_disjoint(ranges_of(kWindows, kStubs)));
//
// What a wrong row does without that is silent: the later of two overlapping windows wins, and the earlier device just
// never hears of those registers.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#include "common/irq_line.h"

namespace sim::common {

// Addresses from `base` on. 64 bits, so that a range may end at the top of the address space and a wrong one may pass it.
struct AddressRange {
    uint64_t base = 0;
    uint64_t size = 0;

    constexpr uint64_t end() const {
        return base + size;
    }
    constexpr bool operator==(const AddressRange&) const = default;
};

// Registers of a device the SoC models. `Module` is the SoC's enum of them; a device with several windows has a row each,
// `offset` being where in the device the window starts.
template <class Module>
struct Window {
    Module module;
    uint32_t base;
    uint32_t size;
    uint32_t offset = 0;
};

// Registers `first` to `last` of a device, from its base, and how the CPU's accesses reach it. On a CPU whose peripherals
// are spread over a register area shared with others (AVR, C166) a device is a list of these instead of one window: its
// engines read plain storage without asking the device.
template <class Access>
struct RegisterRange {
    uint32_t first;
    uint32_t last;
    Access on_read = Access::Plain;
    Access on_write = Access::Plain;
};

// A device of the SoC on such a CPU: where its registers are.
template <class Module, class Access>
struct Placement {
    Module module;
    uint32_t base;
    std::span<const RegisterRange<Access>> registers;
};

// A 32-bit register and a value: one it always reads, or a mask of its bits.
struct RegisterValue {
    uint32_t offset;
    uint32_t value;
};

// Registers of a module the SoC does not model, which are storage (common/registers.h, StubModule).
struct StubWindow {
    std::string_view name;
    uint32_t base;
    uint32_t size;
    std::span<const RegisterValue> fixed = {};
    std::span<const RegisterValue> self_clearing = {};
    bool log_writes = true;
};

// `count` interrupt lines of a device on consecutive sources of the controller.
template <class Soc>
struct IrqRoute {
    int first;
    int count;
    IrqLine& (*line)(Soc& soc, size_t k);
};

// ---- ranges

// A row says what it covers with range(), or has a base and a size.
template <class Row>
constexpr AddressRange range_of(const Row& row) {
    if constexpr (std::is_same_v<Row, AddressRange>) {
        return row;
    } else if constexpr (requires { row.range(); }) {
        return row.range();
    } else {
        return {row.base, row.size};
    }
}

// What the rows of all these tables cover.
template <class... Tables>
constexpr auto ranges_of(const Tables&... tables) {
    std::array<AddressRange, (std::tuple_size_v<Tables> + ... + 0)> out{};
    size_t n = 0;
    const auto take = [&](const auto& table) {
        for (const auto& row : table) {
            out[n++] = range_of(row);
        }
    };
    (take(tables), ...);
    return out;
}

// What the devices of a table of placements cover; a register is `unit` bytes.
template <const auto& Placements, uint32_t Unit>
constexpr auto placed_ranges() {
    constexpr size_t kCount = [] {
        size_t n = 0;
        for (const auto& p : Placements) {
            n += p.registers.size();
        }
        return n;
    }();
    std::array<AddressRange, kCount> out{};
    size_t n = 0;
    for (const auto& p : Placements) {
        for (const auto& r : p.registers) {
            // backwards, it is empty: are_disjoint() refuses that
            out[n++] = {uint64_t{p.base} + r.first, r.last < r.first ? 0 : uint64_t{r.last} - r.first + Unit};
        }
    }
    return out;
}

// None is empty, passes `limit` or overlaps another. By value: it sorts them, so that a few hundred stay within what a
// compiler evaluates.
template <size_t N>
constexpr bool are_disjoint(std::array<AddressRange, N> ranges, uint64_t limit = uint64_t{1} << 32) {
    std::ranges::sort(ranges, {}, &AddressRange::base);
    uint64_t end = 0;
    for (const AddressRange& r : ranges) {
        if (r.size == 0 || r.base < end || r.end() > limit) {
            return false;
        }
        end = r.end();
    }
    return true;
}

// Each starts and ends on a multiple of `unit`: a machine that maps pages would map the rest of the page too.
template <size_t N>
constexpr bool are_aligned(const std::array<AddressRange, N>& ranges, uint64_t unit) {
    return std::ranges::all_of(ranges, [=](const AddressRange& r) { return r.base % unit == 0 && r.size % unit == 0; });
}

// None of `ranges` touches one of `others`.
template <size_t N, size_t M>
constexpr bool are_clear_of(const std::array<AddressRange, N>& ranges, const std::array<AddressRange, M>& others) {
    return std::ranges::none_of(ranges, [&](const AddressRange& a) {
        return std::ranges::any_of(others, [&](const AddressRange& b) { return a.base < b.end() && b.base < a.end(); });
    });
}

// ---- modules and interrupts

// Every module up to `last`, the enum's last one, has a window: one without could never be reached.
template <class Windows, class Module>
constexpr bool has_every_module(const Windows& windows, Module last) {
    for (size_t m = 0; m <= static_cast<size_t>(last); ++m) {
        if (std::ranges::none_of(windows, [=](const auto& w) { return static_cast<size_t>(w.module) == m; })) {
            return false;
        }
    }
    return true;
}

// Every source is one of the controller's (from `lowest` up to but not including `limit`), and none has two lines.
template <class Routes>
constexpr bool sources_are_sound(const Routes& routes, int lowest, int limit) {
    std::array<AddressRange, std::tuple_size_v<Routes>> sources{};
    size_t n = 0;
    for (const auto& r : routes) {
        if (r.first < lowest || r.count <= 0 || r.first > limit - r.count || r.line == nullptr) {
            return false;
        }
        sources[n++] = {static_cast<uint64_t>(r.first), static_cast<uint64_t>(r.count)};
    }
    return are_disjoint(sources);
}

// Connects the devices' lines. Two rows naming one line cannot be told apart at compile time: that throws.
template <class Soc>
void connect(std::span<const IrqRoute<Soc>> routes, Soc& soc, IrqSink& controller) {
    for (const IrqRoute<Soc>& r : routes) {
        for (int k = 0; k < r.count; ++k) {
            IrqLine& line = r.line(soc, static_cast<size_t>(k));
            if (line.connected()) {
                throw std::logic_error("interrupt source " + std::to_string(r.first + k) + ": its line is already source " +
                                       std::to_string(line.source()));
            }
            line = IrqLine(&controller, r.first + k);
        }
    }
}

}  // namespace sim::common
