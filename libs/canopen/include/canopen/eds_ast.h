// SPDX-License-Identifier: GPL-3.0-or-later
//
// The shape of a parsed EDS: the object dictionary a device declares, plus the
// metadata around it that says what the device can do (LSS, which bit rates,
// which of the declared objects are mandatory).
//
// Two things here are easy to get wrong and are worth stating once:
//
//   * Section names are HEXADECIMAL. `[1018]` is index 0x1018, `[1A00sub3]` is
//     index 0x1A00 sub 3. Values inside a section are not -- `DefaultValue=255`
//     is decimal, `DefaultValue=0xFF` is hex. Two different radix rules in one
//     file, and mixing them up silently produces an object dictionary in which
//     nothing is where you asked for it.
//
//   * CiA 306 has no inheritance. An EDS that omits an object is asserting the
//     device does not implement it, however standard that object is. There is
//     no DS301/DS401 baseline to fall back on, so a missing entry is a defect
//     in the file rather than shorthand to be filled in by the reader.
//
// The types are templates over where their contents live. The plain names below
// (ObjectDictionary, SubObject, ...) own theirs. A dictionary read by the
// compiler cannot, because an allocation does not outlive the constant
// evaluation that made it, so it views constexpr arrays and the embedded file.
// Everything that reads a dictionary works on either.
#ifndef CANOPEN_EDS_AST_H
#define CANOPEN_EDS_AST_H

#include "text_parse/flat_map.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace canopen
{

// CiA 301 data type indices. The structured types at the end (0x20..0x23) name
// the shape of a record rather than a scalar, so they have no bit width.
enum class DataType : uint16_t
{
    Boolean = 0x0001,
    Integer8 = 0x0002,
    Integer16 = 0x0003,
    Integer32 = 0x0004,
    Unsigned8 = 0x0005,
    Unsigned16 = 0x0006,
    Unsigned32 = 0x0007,
    Real32 = 0x0008,
    VisibleString = 0x0009,
    OctetString = 0x000A,
    UnicodeString = 0x000B,
    TimeOfDay = 0x000C,
    TimeDifference = 0x000D,
    Domain = 0x000F,
    Integer24 = 0x0010,
    Real64 = 0x0011,
    Integer40 = 0x0012,
    Integer48 = 0x0013,
    Integer56 = 0x0014,
    Integer64 = 0x0015,
    Unsigned24 = 0x0016,
    Unsigned40 = 0x0018,
    Unsigned48 = 0x0019,
    Unsigned56 = 0x001A,
    Unsigned64 = 0x001B,
    PdoCommParameter = 0x0020,
    PdoMapping = 0x0021,
    SdoParameter = 0x0022,
    Identity = 0x0023,
};

// True when the value is one of the enumerators above. An EDS is free to name a
// type we have never heard of; that is a diagnostic, not a cast.
constexpr bool is_known_data_type(uint16_t raw)
{
    switch (static_cast<DataType>(raw))
    {
    case DataType::Boolean:
    case DataType::Integer8:
    case DataType::Integer16:
    case DataType::Integer32:
    case DataType::Unsigned8:
    case DataType::Unsigned16:
    case DataType::Unsigned32:
    case DataType::Real32:
    case DataType::VisibleString:
    case DataType::OctetString:
    case DataType::UnicodeString:
    case DataType::TimeOfDay:
    case DataType::TimeDifference:
    case DataType::Domain:
    case DataType::Integer24:
    case DataType::Real64:
    case DataType::Integer40:
    case DataType::Integer48:
    case DataType::Integer56:
    case DataType::Integer64:
    case DataType::Unsigned24:
    case DataType::Unsigned40:
    case DataType::Unsigned48:
    case DataType::Unsigned56:
    case DataType::Unsigned64:
    case DataType::PdoCommParameter:
    case DataType::PdoMapping:
    case DataType::SdoParameter:
    case DataType::Identity:
        return true;
    }
    return false;
}

// Width in bits, for the fixed-width types. Strings and Domain are
// variable-length and return nullopt, as do the structured types.
constexpr std::optional<uint8_t> data_type_bits(DataType type)
{
    switch (type)
    {
    case DataType::Boolean:
        return 1;
    case DataType::Integer8:
    case DataType::Unsigned8:
        return 8;
    case DataType::Integer16:
    case DataType::Unsigned16:
        return 16;
    case DataType::Integer24:
    case DataType::Unsigned24:
        return 24;
    case DataType::Integer32:
    case DataType::Unsigned32:
    case DataType::Real32:
        return 32;
    case DataType::Integer40:
    case DataType::Unsigned40:
        return 40;
    case DataType::Integer48:
    case DataType::Unsigned48:
    case DataType::TimeOfDay:
    case DataType::TimeDifference:
        return 48;
    case DataType::Integer56:
    case DataType::Unsigned56:
        return 56;
    case DataType::Integer64:
    case DataType::Unsigned64:
    case DataType::Real64:
        return 64;

    // Variable-length, or a description of a record rather than a value.
    case DataType::VisibleString:
    case DataType::OctetString:
    case DataType::UnicodeString:
    case DataType::Domain:
    case DataType::PdoCommParameter:
    case DataType::PdoMapping:
    case DataType::SdoParameter:
    case DataType::Identity:
        return std::nullopt;
    }
    return std::nullopt;
}

constexpr const char* to_string(DataType type)
{
    switch (type)
    {
    case DataType::Boolean: return "BOOLEAN";
    case DataType::Integer8: return "INTEGER8";
    case DataType::Integer16: return "INTEGER16";
    case DataType::Integer24: return "INTEGER24";
    case DataType::Integer32: return "INTEGER32";
    case DataType::Integer40: return "INTEGER40";
    case DataType::Integer48: return "INTEGER48";
    case DataType::Integer56: return "INTEGER56";
    case DataType::Integer64: return "INTEGER64";
    case DataType::Unsigned8: return "UNSIGNED8";
    case DataType::Unsigned16: return "UNSIGNED16";
    case DataType::Unsigned24: return "UNSIGNED24";
    case DataType::Unsigned32: return "UNSIGNED32";
    case DataType::Unsigned40: return "UNSIGNED40";
    case DataType::Unsigned48: return "UNSIGNED48";
    case DataType::Unsigned56: return "UNSIGNED56";
    case DataType::Unsigned64: return "UNSIGNED64";
    case DataType::Real32: return "REAL32";
    case DataType::Real64: return "REAL64";
    case DataType::VisibleString: return "VISIBLE_STRING";
    case DataType::OctetString: return "OCTET_STRING";
    case DataType::UnicodeString: return "UNICODE_STRING";
    case DataType::TimeOfDay: return "TIME_OF_DAY";
    case DataType::TimeDifference: return "TIME_DIFFERENCE";
    case DataType::Domain: return "DOMAIN";
    case DataType::PdoCommParameter: return "PDO_COMM_PARAMETER";
    case DataType::PdoMapping: return "PDO_MAPPING";
    case DataType::SdoParameter: return "SDO_PARAMETER";
    case DataType::Identity: return "IDENTITY";
    }
    return "UNKNOWN";
}

// DS306 defines exactly these six. `rwr` and `rww` mean read-write where the
// write is only meaningful on, respectively, an RPDO and a TPDO.
enum class AccessType
{
    RO,
    WO,
    RW,
    RWR,
    RWW,
    CONST,
};

// Whether an SDO client may write the object at all. `const` is read-only by
// definition and `ro` is read-only by declaration; the rest accept a download.
constexpr bool is_writable(AccessType access)
{
    switch (access)
    {
    case AccessType::WO:
    case AccessType::RW:
    case AccessType::RWR:
    case AccessType::RWW:
        return true;
    case AccessType::RO:
    case AccessType::CONST:
        return false;
    }
    return false;
}

constexpr bool is_readable(AccessType access)
{
    switch (access)
    {
    case AccessType::RO:
    case AccessType::RW:
    case AccessType::RWR:
    case AccessType::RWW:
    case AccessType::CONST:
        return true;
    case AccessType::WO:
        return false;
    }
    return false;
}

constexpr const char* to_string(AccessType access)
{
    switch (access)
    {
    case AccessType::RO: return "ro";
    case AccessType::WO: return "wo";
    case AccessType::RW: return "rw";
    case AccessType::RWR: return "rwr";
    case AccessType::RWW: return "rww";
    case AccessType::CONST: return "const";
    }
    return "?";
}

// EDS ObjectType codes (CiA 306 table 8). VAR carries its value in the object
// section itself; ARRAY and RECORD carry theirs in subN sections.
enum class ObjectCode : uint8_t
{
    Null = 0x00,
    Domain = 0x02,
    DefType = 0x05,
    DefStruct = 0x06,
    Var = 0x07,
    Array = 0x08,
    Record = 0x09,
};

// `$NODEID+0x40000180` and friends. The COB-ID defaults are all written this
// way, so a parser that cannot represent the expression cannot derive a single
// COB-ID from the file -- it can only fall back to the profile constants and
// look like it succeeded.
struct NodeIdExpr
{
    bool usesNodeId { false };
    int64_t constant { 0 };
};

constexpr int64_t resolve_nodeid_expr(const NodeIdExpr& expr, uint8_t nodeId)
{
    return (expr.usesNodeId ? static_cast<int64_t>(nodeId) : 0) + expr.constant;
}

// Owns everything. What a program reading a file at run time wants.
struct OwnedStorage
{
    using Text = std::string;
    template <typename T>
    using List = std::vector<T>;
};

// Text left where it was read from. What the reader builds inside a constant
// evaluation, on the way to EmbeddedStorage.
struct BorrowedStorage
{
    using Text = std::string_view;
    template <typename T>
    using List = std::vector<T>;
};

// Views only, so it can be a constexpr variable. See embedded_eds.h.
struct EmbeddedStorage
{
    using Text = std::string_view;
    template <typename T>
    using List = std::span<const T>;
};

template <typename Text>
using BasicValue = std::variant<std::monostate, uint64_t, int64_t, Text, NodeIdExpr>;

// One entry. Both a subN section and a VAR object section produce this: they
// carry the same keys, and the only difference is where they live.
template <typename Text>
struct BasicSubObject
{
    uint8_t subIndex { 0 };
    Text parameterName;
    ObjectCode objectCode { ObjectCode::Var };
    DataType dataType { DataType::Unsigned8 };
    std::optional<int64_t> lowLimit;
    std::optional<int64_t> highLimit;
    AccessType access { AccessType::RO };
    std::optional<BasicValue<Text>> defaultValue;
    bool pdoMappable { false };
    uint32_t objFlags { 0 };
};

// An entry's declared default, resolved against a node ID so a `$NODEID+...`
// expression yields a number. nullopt when the entry is absent, has no default,
// or has one that is not numeric.
template <typename Text>
constexpr std::optional<uint64_t> resolve_default(const BasicSubObject<Text>* entry,
                                                  uint8_t nodeId)
{
    if (entry == nullptr || !entry->defaultValue.has_value())
    {
        return std::nullopt;
    }

    const BasicValue<Text>& value = *entry->defaultValue;
    if (const auto* number = std::get_if<uint64_t>(&value))
    {
        return *number;
    }
    if (const auto* signedNumber = std::get_if<int64_t>(&value))
    {
        return static_cast<uint64_t>(*signedNumber);
    }
    if (const auto* expr = std::get_if<NodeIdExpr>(&value))
    {
        return static_cast<uint64_t>(resolve_nodeid_expr(*expr, nodeId));
    }
    return std::nullopt;
}

template <typename Storage>
struct BasicObject
{
    using Text = typename Storage::Text;
    template <typename Key, typename T>
    using Map = text_parse::FlatMap<Key, T, typename Storage::template List<std::pair<Key, T>>>;

    uint16_t index { 0 };
    Text parameterName;
    ObjectCode objectCode { ObjectCode::Var };
    // The file's own claim about how many subs follow, kept separately from
    // `subs` so validate() can compare the two.
    std::optional<uint8_t> declaredSubNumber;
    uint32_t objFlags { 0 };
    // A VAR object's own value lives at sub 0 here, so `get(index, 0)` answers
    // for VAR and ARRAY alike and callers need not care which they have.
    Map<uint8_t, BasicSubObject<Text>> subs;

    constexpr bool isVar() const { return objectCode == ObjectCode::Var; }
};

template <typename Text>
struct BasicFileInfo
{
    Text fileName;
    Text description;
    Text createdBy;
    Text modifiedBy;
    uint32_t fileVersion { 0 };
    uint32_t fileRevision { 0 };
    Text edsVersion;
};

// The eight rates CiA 301 defines, in kbit/s.
inline constexpr std::array<uint32_t, 8> kBitrates { 10, 20, 50, 125, 250, 500, 800, 1000 };

template <typename Text>
struct BasicDeviceInfo
{
    Text vendorName;
    uint32_t vendorNumber { 0 };
    Text productName;
    uint32_t productNumber { 0 };
    uint32_t revisionNumber { 0 };
    Text orderCode;
    uint8_t nrOfRxPdo { 0 };
    uint8_t nrOfTxPdo { 0 };

    // Bears directly on reconfiguration: LSS is how node ID and bit rate are
    // changed, and the bit rate table says which values may be asked for.
    bool lssSupported { false };
    // kbit/s -> supported. The keys are the eight CiA 301 rates; the Grayhill
    // keypad declares 10 kbit/s unsupported, matching its manual.
    // Held in place, since eight is all there can be, so that a DeviceInfo can be
    // a constexpr variable.
    text_parse::FlatMap<uint32_t, bool,
                        text_parse::InplaceVector<std::pair<uint32_t, bool>, kBitrates.size()>>
        supportedBitrates;

    bool simpleBootUpMaster { false };
    bool simpleBootUpSlave { false };
    bool dynamicChannelsSupported { false };
    bool groupMessaging { false };
    uint8_t granularity { 0 };
    uint32_t compactPdo { 0 };
};

template <typename Storage>
struct BasicObjectDictionary
{
    using Text = typename Storage::Text;
    template <typename Key, typename T>
    using Map = text_parse::FlatMap<Key, T, typename Storage::template List<std::pair<Key, T>>>;

    BasicFileInfo<Text> fileInfo;
    BasicDeviceInfo<Text> deviceInfo;
    Map<uint16_t, BasicObject<Storage>> objects;

    // What the file declares it contains, as distinct from what it actually
    // contains. validate() compares the two in both directions.
    typename Storage::template List<uint16_t> mandatoryObjects;
    typename Storage::template List<uint16_t> optionalObjects;
    typename Storage::template List<uint16_t> manufacturerObjects;

    // Dummy data type index -> usable as a PDO mapping placeholder.
    Map<uint16_t, bool> dummyUsage;
    typename Storage::template List<Text> comments;

    constexpr const BasicObject<Storage>* get(uint16_t index) const
    {
        const auto it = objects.find(index);
        return it == objects.end() ? nullptr : &it->second;
    }

    constexpr const BasicSubObject<Text>* get(uint16_t index, uint8_t sub) const
    {
        const BasicObject<Storage>* object = get(index);
        if (object == nullptr)
        {
            return nullptr;
        }
        const auto it = object->subs.find(sub);
        return it == object->subs.end() ? nullptr : &it->second;
    }

    // For an entry that has to be there: throws std::out_of_range when it is
    // not, which in a constant expression is a compile error.
    constexpr const BasicSubObject<Text>& at(uint16_t index, uint8_t sub) const
    {
        return objects.at(index).subs.at(sub);
    }

    // The declared default of an entry, resolved against a node ID. See
    // resolve_default().
    constexpr std::optional<uint64_t> defaultValue(uint16_t index, uint8_t sub,
                                                   uint8_t nodeId) const
    {
        return resolve_default(get(index, sub), nodeId);
    }
};

using Value = BasicValue<std::string>;
using SubObject = BasicSubObject<std::string>;
using Object = BasicObject<OwnedStorage>;
using FileInfo = BasicFileInfo<std::string>;
using DeviceInfo = BasicDeviceInfo<std::string>;
using ObjectDictionary = BasicObjectDictionary<OwnedStorage>;

} // namespace canopen

#endif // CANOPEN_EDS_AST_H
