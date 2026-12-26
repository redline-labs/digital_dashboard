// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a PDO actually carries, read out of the object dictionary rather than
// assumed.
//
// A mapping object (0x1600.., 0x1A00..) is an array of UNSIGNED32 words, each
// naming an object dictionary entry and how many of its bits go into the frame:
//
//     31            16 15      8 7      0
//     +---------------+---------+--------+
//     |     index     |   sub   |  bits  |
//     +---------------+---------+--------+
//
// Entries pack into the frame in sub-index order, least significant bit of the
// first entry at bit 0 of byte 0. That is the whole layout rule, and it is why
// hardcoding "buttons are bytes 0..2" is a guess that happens to be right:
// 0x1A00 says 0x6000:01/02/03 at 8 bits each, and byte offsets follow.
#ifndef CANOPEN_PDO_MAPPING_H
#define CANOPEN_PDO_MAPPING_H

#include "canopen/eds_ast.h"
#include "text_parse/message.h"

#include <cstdint>
#include <string>
#include <vector>

namespace canopen
{

template <typename Text>
struct BasicPdoMappingEntry
{
    uint16_t index { 0 };
    uint8_t sub { 0 };
    // Width taken from the mapping word, not from the target's DataType. The
    // two should agree; read_pdo_mapping() reports it when they do not.
    uint8_t bits { 0 };
    // Where this entry starts in the frame, in bits from the start of byte 0.
    uint8_t bitOffset { 0 };
    // The name of the object it points at, when the file declares one. Useful
    // for generated accessors and for logs.
    Text parameterName;
};

template <typename Text>
struct BasicPdoMapping
{
    std::vector<BasicPdoMappingEntry<Text>> entries;
    uint16_t totalBits { 0 };
    // Anything wrong with the mapping, phrased for a diagnostic. Kept here
    // rather than returned separately so a caller that only wants the layout
    // can ignore it.
    std::vector<std::string> problems;

    // Whole bytes, rounded up. Mappings that are not byte-aligned are legal but
    // do not occur on this device.
    constexpr uint8_t lengthBytes() const { return static_cast<uint8_t>((totalBits + 7) / 8); }
};

using PdoMappingEntry = BasicPdoMappingEntry<std::string>;
using PdoMapping = BasicPdoMapping<std::string>;

constexpr bool is_rpdo_mapping_index(uint16_t index)
{
    return index >= 0x1600 && index <= 0x17FF;
}

constexpr bool is_tpdo_mapping_index(uint16_t index)
{
    return index >= 0x1A00 && index <= 0x1BFF;
}

constexpr bool is_pdo_mapping_index(uint16_t index)
{
    return is_rpdo_mapping_index(index) || is_tpdo_mapping_index(index);
}

// The communication parameter object paired with a mapping object: 0x1600 is
// configured by 0x1400, 0x1A00 by 0x1800.
constexpr uint16_t communication_index_for_mapping(uint16_t mappingIndex)
{
    if (is_rpdo_mapping_index(mappingIndex))
    {
        return static_cast<uint16_t>(mappingIndex - 0x0200);
    }
    if (is_tpdo_mapping_index(mappingIndex))
    {
        return static_cast<uint16_t>(mappingIndex - 0x0200);
    }
    return 0;
}

// Decode a mapping object. An object that is not a mapping object, or is
// absent, yields an empty mapping with a problem recorded.
//
// Works on an owned dictionary and an embedded one alike.
template <typename Storage>
constexpr BasicPdoMapping<typename Storage::Text>
read_pdo_mapping(const BasicObjectDictionary<Storage>& od, uint16_t mappingIndex)
{
    using text_parse::Hex;
    using text_parse::message;
    using Text = typename Storage::Text;

    BasicPdoMapping<Text> mapping;

    if (!is_pdo_mapping_index(mappingIndex))
    {
        mapping.problems.push_back(
            message("0x", Hex { mappingIndex, 4 }, " is not a PDO mapping index"));
        return mapping;
    }

    const auto* object = od.get(mappingIndex);
    if (object == nullptr)
    {
        mapping.problems.push_back(message("[", Hex { mappingIndex, 4 }, "] is missing"));
        return mapping;
    }

    // sub 0 says how many of the following entries are active. An entry beyond
    // that count is still declared in the file but is not in the frame, so the
    // count -- not the section count -- decides the layout.
    size_t active = object->subs.size() > 0 ? object->subs.size() - 1 : 0;
    const auto* sub0 = od.get(mappingIndex, 0);
    if (sub0 != nullptr && sub0->defaultValue.has_value())
    {
        if (const auto* declared = std::get_if<uint64_t>(&*sub0->defaultValue))
        {
            active = static_cast<size_t>(*declared);
        }
    }

    uint8_t bitOffset = 0;
    for (size_t position = 1; position <= active; ++position)
    {
        const uint8_t sub = static_cast<uint8_t>(position);
        const auto* entry = od.get(mappingIndex, sub);
        if (entry == nullptr)
        {
            mapping.problems.push_back(message("[", Hex { mappingIndex, 4 }, "sub0] claims ",
                                               active, " entries but sub ", sub, " is missing"));
            break;
        }

        const std::string where = message("[", Hex { mappingIndex, 4 }, "sub", Hex { sub }, "]");
        if (!entry->defaultValue.has_value())
        {
            mapping.problems.push_back(message(where, " has no DefaultValue to map"));
            continue;
        }

        const auto* word = std::get_if<uint64_t>(&*entry->defaultValue);
        if (word == nullptr)
        {
            mapping.problems.push_back(message(where, " mapping value is not a number"));
            continue;
        }

        BasicPdoMappingEntry<Text> decoded;
        decoded.index = static_cast<uint16_t>((*word >> 16) & 0xFFFF);
        decoded.sub = static_cast<uint8_t>((*word >> 8) & 0xFF);
        decoded.bits = static_cast<uint8_t>(*word & 0xFF);
        decoded.bitOffset = bitOffset;

        // A zero-length entry is the CiA way of reserving space with a dummy
        // type; a zero index with a non-zero length is a malformed word.
        if (decoded.index != 0)
        {
            const std::string what
                = message("0x", Hex { decoded.index, 4 }, ":", Hex { decoded.sub, 2 });
            const auto* target = od.get(decoded.index, decoded.sub);
            if (target == nullptr)
            {
                mapping.problems.push_back(
                    message(where, " maps ", what, ", which the file does not declare"));
            }
            else
            {
                decoded.parameterName = target->parameterName;
                if (!target->pdoMappable)
                {
                    mapping.problems.push_back(message(where, " maps ", what, " '",
                                                       target->parameterName,
                                                       "', which is marked PDOMapping=0"));
                }
                if (auto width = data_type_bits(target->dataType))
                {
                    if (*width != decoded.bits)
                    {
                        mapping.problems.push_back(message(
                            where, " maps ", decoded.bits, " bits of ", what, ", which is ",
                            to_string(target->dataType), " (", *width, " bits)"));
                    }
                }
            }
        }

        bitOffset = static_cast<uint8_t>(bitOffset + decoded.bits);
        mapping.totalBits = static_cast<uint16_t>(mapping.totalBits + decoded.bits);
        mapping.entries.push_back(std::move(decoded));
    }

    return mapping;
}

} // namespace canopen

#endif // CANOPEN_PDO_MAPPING_H
