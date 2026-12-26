// Snapshot helpers: a plain value goes out as its bytes and comes back the same way. Snapshots stay in
// memory, so the layout only has to be the same for save and load.
//
// Equal states give equal bytes, so snapshots can be compared: a struct with padding, whose bytes are whatever lay
// there, does not compile. Name the bytes (`uint8_t unused = 0`).
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "common/common.h"
#include "helpers/can_frame.h"

namespace sim::common {

// Whether every byte of a T belongs to a member. Reading a padding byte is no constant expression, so a T with one stops
// the build here rather than returning false.
template <class T>
consteval bool bytes_all_members() {
    if constexpr (!std::has_unique_object_representations_v<T>) {  // (false for a double as well)
        const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(T)>>(T{});
        unsigned sum = 0;
        for (const uint8_t byte : bytes) {
            sum += byte;
        }
        return sum <= 0xFF * sizeof(T);
    }
    return true;
}

template <class T>
void put_value(std::vector<uint8_t>& out, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    if constexpr (std::is_class_v<T>) {
        static_assert(bytes_all_members<T>(), "padding in a snapshot");
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <class T>
void get_value(const uint8_t*& p, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(&value, p, sizeof(T));
    p += sizeof(T);
}

// A CAN frame has padding and is not ours to change: member by member. (A member added to it stops the build here.)
inline void put_value(std::vector<uint8_t>& out, const helpers::CanFrame& frame) {
    const auto& [id, len, extended, fd, rtr, brs, esi, error, timestamp, data] = frame;
    put_value(out, id);
    put_value(out, timestamp);
    put_value(out, std::array{len, uint8_t(extended), uint8_t(fd), uint8_t(rtr), uint8_t(brs), uint8_t(esi), uint8_t(error)});
    put_value(out, data);
}

inline void get_value(const uint8_t*& p, helpers::CanFrame& frame) {
    get_value(p, frame.id);
    get_value(p, frame.timestampUs);
    std::array<uint8_t, 7> small{};
    get_value(p, small);
    frame.len = small[0];
    frame.isExtended = small[1] != 0;
    frame.isFD = small[2] != 0;
    frame.isRTR = small[3] != 0;
    frame.isBRS = small[4] != 0;
    frame.isESI = small[5] != 0;
    frame.isError = small[6] != 0;
    get_value(p, frame.data);
}

}  // namespace sim::common
