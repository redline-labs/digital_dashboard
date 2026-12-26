// Everything on the PDM that has a name: the battery, the outputs with their loads, the inputs, and what the firmware
// makes of them. Setting one changes the harness, which the stimulus carries to the connector. The target
// (top/target.h) adds the names that depend on the firmware's data stream, and the loads and inputs given as text.
#pragma once

#include <array>
#include <cstddef>
#include <string>

#include "common/signal.h"
#include "pdm32/top/instance.h"

namespace sim::pdm32 {

using Signal = common::Signal<Instance>;

// Where the firmware (PDM Manager 1.9's) keeps a byte for each output and each input.
inline constexpr size_t kOutputStatusBytes = 0x0293;
inline constexpr size_t kInputRawBytes = 0x01E4;

inline constexpr double kMaxBatteryVolts = 40;
inline constexpr double kMaxInputVolts = 60;  // beyond the 51 V full scale, to see it saturate
inline constexpr double kMaxLoadOhms = 1e6;

namespace detail {

using Read = double (*)(Instance&, size_t);

// out[1]field .. out[32]field, or in[1]field .. in[23]field
template <size_t N>
constexpr std::array<Signal, N> row(const std::array<common::IndexedName, N>& names, std::string_view unit, Read read) {
    std::array<Signal, N> out{};
    for (size_t k = 0; k < N; k++) {
        out[k] = {.name = names[k].view(), .unit = unit, .read = read, .which = k};
    }
    return out;
}
constexpr auto output_names(std::string_view field) {
    return common::indexed_names<Pdm32Board::kOutputs>("out[", field);
}
constexpr auto input_names(std::string_view field) {
    return common::indexed_names<Pdm32Board::kInputs>("in[", field);
}

inline constexpr auto kPin = output_names("].pin");
inline constexpr auto kVolts = output_names("].v");
inline constexpr auto kAmperes = output_names("].i");
inline constexpr auto kJunction = output_names("].tj");
inline constexpr auto kShutdown = output_names("].shutdown");
inline constexpr auto kStatus = output_names("].status");
inline constexpr auto kInputRaw = input_names("].raw");

}  // namespace detail

inline constexpr auto kLoadNames = detail::output_names("].load");
inline constexpr auto kInputNames = detail::input_names("].v");

inline constexpr auto kLoadSignals = [] {
    // infinite when nothing is connected
    auto out = detail::row(kLoadNames, "ohm", [](Instance& in, size_t k) { return in.board.load(k); });
    for (Signal& s : out) {
        s.write = [](Instance& in, size_t k, double ohms) {
            in.harness.loads[k] = plant::Load::resistive(ohms);
            in.stimulus->apply();
            return std::string{};
        };
        s.high = kMaxLoadOhms;
    }
    return out;
}();
inline constexpr auto kInputSignals = [] {
    // an open input reads the battery, through its pull-up
    auto out = detail::row(kInputNames, "V", [](Instance& in, size_t k) { return in.board.input_voltage(k); });
    for (Signal& s : out) {
        s.write = [](Instance& in, size_t k, double volts) {
            in.harness.inputs[k] = {.open = false, .volts = volts};
            in.stimulus->apply();
            return std::string{};
        };
        s.high = kMaxInputVolts;
    }
    return out;
}();

inline constexpr auto kSignals = common::joined(
    std::to_array<Signal>({{.name = "battery",
                            .unit = "V",
                            .read = [](Instance& in, size_t) { return in.board.battery(); },
                            .write =
                                [](Instance& in, size_t, double volts) {
                                    in.harness.battery_v = volts;
                                    in.stimulus->apply();
                                    return std::string{};
                                },
                            .low = 0,
                            .high = kMaxBatteryVolts}}),
    detail::row(detail::kPin, "", [](Instance& in, size_t k) { return in.board.gate(k) ? 1.0 : 0.0; }),
    detail::row(detail::kVolts, "V", [](Instance& in, size_t k) { return in.board.output(k).output_voltage(); }),
    detail::row(detail::kAmperes, "A", [](Instance& in, size_t k) { return in.board.output(k).current(); }),
    detail::row(detail::kJunction, "C", [](Instance& in, size_t k) { return in.board.output(k).junction_temperature(); }),
    detail::row(detail::kShutdown, "",
                [](Instance& in, size_t k) { return in.board.output(k).thermal_shutdown() ? 1.0 : 0.0; }),
    kLoadSignals,
    detail::row(detail::kStatus, "", [](Instance& in, size_t k) { return double(in.m().mem.bytes[kOutputStatusBytes + k]); }),
    kInputSignals,
    detail::row(detail::kInputRaw, "", [](Instance& in, size_t k) { return double(in.m().mem.bytes[kInputRawBytes + k]); }));
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::pdm32
