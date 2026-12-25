#include "host/debug/names.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <regex>

#include "host/control.h"

namespace sim::common {

namespace {

const std::regex kName(R"(^([A-Za-z_]\w*|\$[0-9A-Fa-f]+|0[xX][0-9A-Fa-f]+)(?:\[(\d+)\])?(?:\.([wlf]))?$)");

std::optional<uint64_t> parse_address(const std::string& text) {
    try {
        if (text.size() > 1 && text[0] == '$') {
            return std::stoull(text.substr(1), nullptr, 16);
        }
        if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
            return std::stoull(text.substr(2), nullptr, 16);
        }
    } catch (const std::exception&) {
    }
    return std::nullopt;
}

}  // namespace

std::optional<MemoryName> memory_name(const DebugTarget& target, const std::string& name) {
    std::smatch m;
    if (!std::regex_match(name, m, kName)) {
        return std::nullopt;
    }
    MemoryName out;
    if (const auto a = parse_address(m[1].str())) {
        out.address = *a;
    } else if (const Symbol* s = target.symbols().find(m[1].str())) {
        out.address = s->address;
    } else {
        return std::nullopt;
    }
    if (m[2].matched) {
        try {
            out.address += std::stoull(m[2].str());
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    if (m[3].matched) {
        const char w = m[3].str()[0];
        out.size = w == 'w' ? 2 : 4;
        out.real = w == 'f';
    }
    return out;
}

std::optional<Extent> memory_extent(DebugTarget& target, const std::string& name) {
    if (target.source() != nullptr) {
        std::string error;
        if (const auto v = target.source()->evaluate(target, name, error)) {
            return v->address ? std::optional(Extent{*v->address, *v->address + v->bytes.size()}) : std::nullopt;
        }
        if (!error.empty()) {
            return std::nullopt;
        }
    }
    const auto mem = memory_name(target, name);
    if (!mem) {
        return std::nullopt;
    }
    uint64_t size = mem->size;
    if (const Symbol* const s = target.symbols().find(name); s != nullptr) {
        size = s->size;  // the name alone is all of it
    }
    return Extent{mem->address, mem->address + size};
}

std::optional<double> read_name(DebugTarget& target, const std::string& name, std::string& error) {
    if (name == "t") {
        return target.seconds();
    }
    if (const auto r = target.read_register(name)) {
        return double(*r);
    }
    if (const auto v = target.read_device_name(name, error)) {
        return v;
    }
    if (!error.empty()) {
        return std::nullopt;
    }
    if (target.source() != nullptr) {
        if (const auto value = target.source()->evaluate(target, name, error)) {
            const auto number = target.source()->number(target, *value);
            if (!number) {
                error = name + ": a " + value->type + " is not a number; name a part of it";
            }
            return number;
        }
        if (!error.empty()) {
            return std::nullopt;
        }
    }
    if (const auto mem = memory_name(target, name)) {
        uint8_t bytes[4] = {};
        if (!target.peek(mem->address, bytes, mem->size)) {
            error = name + ": nothing at that address";
            return std::nullopt;
        }
        uint32_t v = 0;
        for (unsigned k = 0; k < mem->size; ++k) {
            v = (v << 8) | bytes[target.little_endian() ? mem->size - 1 - k : k];
        }
        return mem->real ? double(std::bit_cast<float>(v)) : double(v);
    }
    error = name + ": unknown name";
    return std::nullopt;
}

std::string set_name(DebugTarget& target, const std::string& name, const nlohmann::json& value, bool allow_write) {
    if (const auto done = target.write_device_name(name, value)) {
        return *done;
    }
    if (target.read_register(name)) {
        if (!allow_write) {
            return name + ": register writes need --allow-write";
        }
        const auto v = parse_number(value);
        if (!v || *v < 0) {
            return name + ": expected a number";
        }
        return target.write_register(name, uint64_t(*v)) ? "" : name + ": not writable";
    }
    if (target.source() != nullptr) {
        std::string error;
        if (const auto known = target.source()->evaluate(target, name, error)) {
            if (!allow_write) {
                return name + ": memory writes need --allow-write";
            }
            if (!known->address) {
                return name + ": it is in a register; write that";
            }
            const auto v = parse_number(value);
            const auto bytes = v ? target.source()->bytes_of(target, known->type, *v) : std::nullopt;
            if (!bytes) {
                return name + ": expected a number that fits a " + known->type;
            }
            return target.poke(*known->address, bytes->data(), bytes->size()) ? "" : name + ": not writable";
        }
        if (!error.empty()) {
            return error;
        }
    }
    if (const auto mem = memory_name(target, name)) {
        if (!allow_write) {
            return name + ": memory writes need --allow-write";
        }
        const auto v = parse_number(value);
        if (!v) {
            return name + ": expected a number";
        }
        uint32_t bits;
        if (mem->real) {
            bits = std::bit_cast<uint32_t>(float(*v));
        } else {
            const double limit = mem->size == 1 ? 255.0 : mem->size == 2 ? 65535.0 : 4294967295.0;
            if (*v < 0 || *v > limit) {
                return name + ": out of range for " + std::to_string(mem->size) + " byte(s)";
            }
            bits = uint32_t(*v);
        }
        std::array<uint8_t, 4> bytes{};
        const unsigned size = std::min(mem->size, unsigned(bytes.size()));
        for (unsigned k = 0; k < size; ++k) {
            const unsigned shift = target.little_endian() ? k : size - 1 - k;
            bytes[k] = uint8_t(bits >> (8 * shift));
        }
        return target.poke(mem->address, bytes.data(), size) ? "" : name + ": not writable";
    }
    return name + ": unknown name";
}

}  // namespace sim::common
