// SPDX-License-Identifier: GPL-3.0-or-later
//
// The EDS reader itself. Constexpr throughout, so the same code reads a file
// handed to the program and a file embedded in it.
//
// Include eds_parser.h to read an EDS at run time, or embedded_eds.h to have
// the compiler read one. This header is what both are made of.
#ifndef CANOPEN_EDS_READER_H
#define CANOPEN_EDS_READER_H

#include "canopen/eds_ast.h"
#include "canopen/pdo_mapping.h"
#include "text_parse/chars.h"
#include "text_parse/diagnostic.h"
#include "text_parse/lines.h"
#include "text_parse/message.h"
#include "text_parse/number.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace canopen
{

using text_parse::Diagnostic;
using text_parse::Severity;
using text_parse::to_string;

template <typename Storage>
struct BasicParseResult
{
    BasicObjectDictionary<Storage> od;
    std::vector<Diagnostic> diagnostics;

    // Whether nothing was reported at Error severity. Note that this is not
    // "the parse produced something" -- a malformed line is skipped and the
    // rest of the file is still read, so a result can be both unusable as a
    // whole and useful for finding out why.
    constexpr bool ok() const { return !text_parse::has_errors(diagnostics); }
};

namespace eds
{
namespace detail
{

using text_parse::Hex;
using text_parse::iequals;
using text_parse::is_hex_digit;
using text_parse::istarts_with;
using text_parse::message;
using text_parse::trim;

// Values inside a section are decimal unless they carry an `0x` prefix. This is
// the opposite of the rule for section names, which are always hexadecimal --
// see the note at the top of eds_ast.h.
constexpr std::optional<uint64_t> parse_uint(std::string_view text)
{
    const std::string_view s = trim(text);
    if (s.size() > 2 && istarts_with(s, "0x"))
    {
        return text_parse::parse_unsigned(s.substr(2), 16);
    }
    return text_parse::parse_unsigned(s);
}

constexpr std::optional<int64_t> parse_int(std::string_view text)
{
    std::string_view s = trim(text);
    const bool negative = s.starts_with('-');
    if (negative || s.starts_with('+'))
    {
        s.remove_prefix(1);
    }

    // Signed limits in the wild are small; anything that would wrap is a
    // malformed file rather than a value we should try to represent.
    const auto magnitude = parse_uint(s);
    if (!magnitude.has_value() || *magnitude > static_cast<uint64_t>(INT64_MAX))
    {
        return std::nullopt;
    }
    const int64_t value = static_cast<int64_t>(*magnitude);
    return negative ? -value : value;
}

// `$NODEID+0x40000180`, `$NODEID - 16`, or a bare `$NODEID`.
constexpr std::optional<NodeIdExpr> parse_nodeid_expr(std::string_view text)
{
    const std::string_view s = trim(text);
    constexpr std::string_view marker = "$NODEID";
    if (!istarts_with(s, marker))
    {
        return std::nullopt;
    }

    const std::string_view rest = trim(s.substr(marker.size()));
    if (rest.empty())
    {
        return NodeIdExpr { true, 0 };
    }

    const char sign = rest[0];
    if (sign != '+' && sign != '-')
    {
        return std::nullopt;
    }

    auto magnitude = parse_uint(rest.substr(1));
    if (!magnitude.has_value() || *magnitude > static_cast<uint64_t>(INT64_MAX))
    {
        return std::nullopt;
    }

    const int64_t constant = static_cast<int64_t>(*magnitude);
    return NodeIdExpr { true, sign == '+' ? constant : -constant };
}

template <typename Text>
constexpr BasicValue<Text> parse_value(std::string_view text)
{
    const std::string_view s = trim(text);
    if (s.empty())
    {
        return std::monostate {};
    }
    if (auto expr = parse_nodeid_expr(s))
    {
        return *expr;
    }
    if (s[0] == '-')
    {
        if (auto number = parse_int(s))
        {
            return *number;
        }
    }
    if (auto number = parse_uint(s))
    {
        return *number;
    }
    return Text(s);
}

constexpr bool parse_bool(std::string_view text)
{
    auto number = parse_uint(text);
    return number.has_value() && *number != 0;
}

// ============================================================================
// Diagnostics
// ============================================================================

// Where a value came from. A position is a line and a column rather than an
// opaque pointer: every line is numbered as it is read.
struct Position
{
    int line { 0 };
    int column { 1 };
};

class DiagnosticSink
{
public:
    constexpr explicit DiagnosticSink(std::vector<Diagnostic>& out)
        : out_(out)
    {
    }

    constexpr void error(Position at, std::string text)
    {
        out_.push_back(Diagnostic { Severity::Error, at.line, at.column, std::move(text) });
    }

    constexpr void warn(Position at, std::string text)
    {
        out_.push_back(Diagnostic { Severity::Warning, at.line, at.column, std::move(text) });
    }

private:
    std::vector<Diagnostic>& out_;
};

// ============================================================================
// Section classification
// ============================================================================

enum class SectionKind
{
    FileInfo,
    DeviceInfo,
    Comments,
    DummyUsage,
    MandatoryObjects,
    OptionalObjects,
    ManufacturerObjects,
    Object,
    SubObject,
    // A section we recognise by name and deliberately do not model.
    KnownIgnored,
    Unknown,
};

struct SectionId
{
    SectionKind kind { SectionKind::Unknown };
    uint16_t index { 0 };
    uint8_t sub { 0 };
};

// `[1A00sub3]` -> index 0x1A00, sub 3. Both numbers are hexadecimal: CiA 306
// writes the index as four hex digits and the sub-index as one or two, which
// for subs 0..9 is indistinguishable from decimal and for sub 10 upwards is
// not. Reading either as decimal is the bug that made `od.get(0x1018)` return
// nothing while every test still passed.
constexpr std::optional<SectionId> classify_object_section(std::string_view name)
{
    if (name.size() < 4)
    {
        return std::nullopt;
    }
    for (size_t i = 0; i < 4; ++i)
    {
        if (!is_hex_digit(name[i]))
        {
            return std::nullopt;
        }
    }

    const auto index = text_parse::parse_unsigned(name.substr(0, 4), 16);
    if (!index.has_value())
    {
        return std::nullopt;
    }

    if (name.size() == 4)
    {
        return SectionId { SectionKind::Object, static_cast<uint16_t>(*index), 0 };
    }

    const std::string_view tail = name.substr(4);
    if (!istarts_with(tail, "sub"))
    {
        return std::nullopt;
    }

    const std::string_view digits = tail.substr(3);
    const auto sub = text_parse::parse_unsigned(digits, 16);
    if (!sub.has_value() || digits.size() > 2)
    {
        return std::nullopt;
    }

    return SectionId { SectionKind::SubObject, static_cast<uint16_t>(*index),
                       static_cast<uint8_t>(*sub) };
}

constexpr SectionId classify_section(std::string_view name)
{
    if (iequals(name, "FileInfo")) return { SectionKind::FileInfo, 0, 0 };
    if (iequals(name, "DeviceInfo")) return { SectionKind::DeviceInfo, 0, 0 };
    if (iequals(name, "Comments")) return { SectionKind::Comments, 0, 0 };
    if (iequals(name, "DummyUsage")) return { SectionKind::DummyUsage, 0, 0 };
    if (iequals(name, "MandatoryObjects")) return { SectionKind::MandatoryObjects, 0, 0 };
    if (iequals(name, "OptionalObjects")) return { SectionKind::OptionalObjects, 0, 0 };
    if (iequals(name, "ManufacturerObjects")) return { SectionKind::ManufacturerObjects, 0, 0 };

    // Named in CiA 306 but carrying nothing this library acts on. Listed so a
    // conforming file does not produce a warning on every run.
    constexpr std::string_view knownIgnored[] = {
        "VirtualDeviceDefinitions", "StandardDataTypes", "SupportedModules",
        "DeviceComissioning",       "DeviceCommissioning", "Tools",
    };
    for (std::string_view candidate : knownIgnored)
    {
        if (iequals(name, candidate))
        {
            return { SectionKind::KnownIgnored, 0, 0 };
        }
    }

    if (auto object = classify_object_section(name))
    {
        return *object;
    }

    return { SectionKind::Unknown, 0, 0 };
}

// ============================================================================
// Section body reading
// ============================================================================

// One `key=value`, viewing the text being read.
struct Entry
{
    std::string_view key;
    std::string_view value;
    Position position;
};

// A bracketed name and what was written under it.
struct Section
{
    std::string_view name;
    Position position;
    std::vector<Entry> entries;
};

// Splits the file into sections and each into its entries, reporting anything
// that is neither a comment, a blank line, nor `key=value`. A bad line costs a
// diagnostic and nothing else: the rest of the file is still read.
//
// Nothing here knows what an object dictionary is. That is deliberate. A reader
// that decided at this point which sections were objects once dropped `[1A00]`
// -- `A` is not a decimal digit -- and TPDO1's whole mapping with it. Every
// section reaches the caller, and a name that makes no sense becomes a
// diagnostic there rather than a missing object.
constexpr std::vector<Section> read_sections(std::string_view text, DiagnosticSink& diagnostics)
{
    std::vector<Section> sections;
    // Whether lines have a section to go to. They have none before the first
    // header or under one that could not be read, and filing the latter under
    // the previous section would overwrite that object with another's values.
    bool inSection = false;
    bool complained = false;

    text_parse::LineReader reader(text);
    while (const auto line = reader.next())
    {
        const std::string_view content = trim(line->text);
        const Position position { line->number, 1 };
        if (content.empty() || content[0] == ';' || content[0] == '#')
        {
            continue;
        }

        // Only at the start of a line; a `[` anywhere else is ordinary text.
        if (content[0] == '[')
        {
            const size_t close = content.find(']');
            inSection = close != std::string_view::npos;
            complained = !inSection;
            if (inSection)
            {
                // Anything after the bracket is ignored; some tools write a
                // comment there.
                sections.push_back(
                    Section { trim(content.substr(1, close - 1)), position, {} });
            }
            else
            {
                diagnostics.error(position, message("section name has no closing ']': '", content,
                                                    "'; its lines are ignored"));
            }
            continue;
        }

        if (!inSection)
        {
            // Once, not per line: a file that is not an EDS is all such lines.
            if (!complained)
            {
                diagnostics.error(position, "text before the first [section]");
                complained = true;
            }
            continue;
        }

        const size_t equals = content.find('=');
        if (equals == std::string_view::npos)
        {
            diagnostics.error(position, message("expected 'key=value', got '", content, "'"));
            continue;
        }

        const Entry entry { trim(content.substr(0, equals)), trim(content.substr(equals + 1)),
                            position };
        if (entry.key.empty())
        {
            diagnostics.error(position, "key is empty");
            continue;
        }
        sections.back().entries.push_back(entry);
    }

    return sections;
}

constexpr const Entry* find(const std::vector<Entry>& entries, std::string_view key)
{
    for (const auto& entry : entries)
    {
        if (iequals(entry.key, key))
        {
            return &entry;
        }
    }
    return nullptr;
}

// ============================================================================
// Object and sub-object bodies
// ============================================================================

// The keys that describe a single entry. A VAR object section and a subN
// section carry exactly the same set, which is why one function reads both --
// the previous parser read them only for subN sections, leaving every VAR
// object (0x1000, 0x1001, 0x1017, ...) with nothing but a name.
template <typename Text>
constexpr void read_entry_body(const std::vector<Entry>& entries, BasicSubObject<Text>& out,
                               DiagnosticSink& diagnostics)
{
    std::optional<Position> defaultValuePosition;

    for (const auto& entry : entries)
    {
        if (iequals(entry.key, "ParameterName"))
        {
            out.parameterName = Text(entry.value);
        }
        else if (iequals(entry.key, "ObjectType"))
        {
            if (auto raw = parse_uint(entry.value))
            {
                out.objectCode = static_cast<ObjectCode>(*raw);
            }
            else if (!entry.value.empty())
            {
                diagnostics.error(entry.position,
                                  message("ObjectType is not a number: '", entry.value, "'"));
            }
        }
        else if (iequals(entry.key, "DataType"))
        {
            if (auto raw = parse_uint(entry.value))
            {
                if (!is_known_data_type(static_cast<uint16_t>(*raw)))
                {
                    diagnostics.warn(entry.position,
                                     message("unknown DataType 0x", Hex { *raw, 4 }));
                }
                out.dataType = static_cast<DataType>(*raw);
            }
            else if (!entry.value.empty())
            {
                diagnostics.error(entry.position,
                                  message("DataType is not a number: '", entry.value, "'"));
            }
        }
        else if (iequals(entry.key, "LowLimit") || iequals(entry.key, "HighLimit"))
        {
            // An empty limit is how an EDS says "unbounded", and it is written
            // that way throughout the Grayhill file. Only a non-empty value
            // that fails to parse is an error.
            if (entry.value.empty())
            {
                continue;
            }
            auto limit = parse_int(entry.value);
            if (!limit.has_value())
            {
                diagnostics.error(entry.position,
                                  message(entry.key, " is not a number: '", entry.value, "'"));
                continue;
            }
            if (iequals(entry.key, "LowLimit"))
            {
                out.lowLimit = *limit;
            }
            else
            {
                out.highLimit = *limit;
            }
        }
        else if (iequals(entry.key, "AccessType"))
        {
            if (iequals(entry.value, "ro")) out.access = AccessType::RO;
            else if (iequals(entry.value, "wo")) out.access = AccessType::WO;
            else if (iequals(entry.value, "rw")) out.access = AccessType::RW;
            else if (iequals(entry.value, "rwr")) out.access = AccessType::RWR;
            else if (iequals(entry.value, "rww")) out.access = AccessType::RWW;
            else if (iequals(entry.value, "const")) out.access = AccessType::CONST;
            else
            {
                // Not a warning: leaving the RO default in place would make a
                // writable object look read-only, and the reconfiguration tool
                // decides what it may write from exactly this field.
                diagnostics.error(entry.position,
                                  message("unknown AccessType '", entry.value, "'"));
            }
        }
        else if (iequals(entry.key, "DefaultValue"))
        {
            auto value = parse_value<Text>(entry.value);
            if (!std::holds_alternative<std::monostate>(value))
            {
                out.defaultValue = std::move(value);
                defaultValuePosition = entry.position;
            }
        }
        else if (iequals(entry.key, "PDOMapping"))
        {
            out.pdoMappable = parse_bool(entry.value);
        }
        else if (iequals(entry.key, "ObjFlags"))
        {
            if (auto flags = parse_uint(entry.value))
            {
                out.objFlags = static_cast<uint32_t>(*flags);
            }
        }
    }

    // A default that is neither a number nor a $NODEID expression is text, and
    // for a string-typed object that is exactly right -- 0x1008's default
    // really is the word "manufacturer". Only complain when a numeric object
    // has a default that could not be read as a number, which is the case that
    // silently produces a zero somewhere downstream. Checked after the loop
    // because DataType is not required to appear before DefaultValue.
    if (defaultValuePosition.has_value() && out.defaultValue.has_value())
    {
        if (const auto* text = std::get_if<Text>(&*out.defaultValue))
        {
            const bool isTextType = out.dataType == DataType::VisibleString
                || out.dataType == DataType::OctetString
                || out.dataType == DataType::UnicodeString || out.dataType == DataType::Domain;
            if (!isTextType)
            {
                diagnostics.error(*defaultValuePosition,
                                  message("DefaultValue '", *text,
                                          "' is not a number or a $NODEID expression, but the object is ",
                                          to_string(out.dataType)));
            }
        }
    }
}

// ============================================================================
// Metadata sections
// ============================================================================

template <typename Text>
constexpr void read_file_info(const std::vector<Entry>& entries, BasicFileInfo<Text>& out)
{
    for (const auto& entry : entries)
    {
        if (iequals(entry.key, "FileName")) out.fileName = Text(entry.value);
        else if (iequals(entry.key, "Description")) out.description = Text(entry.value);
        else if (iequals(entry.key, "CreatedBy")) out.createdBy = Text(entry.value);
        else if (iequals(entry.key, "ModifiedBy")) out.modifiedBy = Text(entry.value);
        else if (iequals(entry.key, "EDSVersion")) out.edsVersion = Text(entry.value);
        else if (iequals(entry.key, "FileVersion"))
        {
            if (auto n = parse_uint(entry.value)) out.fileVersion = static_cast<uint32_t>(*n);
        }
        else if (iequals(entry.key, "FileRevision"))
        {
            if (auto n = parse_uint(entry.value)) out.fileRevision = static_cast<uint32_t>(*n);
        }
    }
}

template <typename Text>
constexpr void read_device_info(const std::vector<Entry>& entries, BasicDeviceInfo<Text>& out)
{
    for (const auto& entry : entries)
    {
        if (iequals(entry.key, "VendorName") || iequals(entry.key, "Vendorname"))
        {
            out.vendorName = Text(entry.value);
        }
        else if (iequals(entry.key, "ProductName")) out.productName = Text(entry.value);
        else if (iequals(entry.key, "OrderCode")) out.orderCode = Text(entry.value);
        else if (iequals(entry.key, "VendorNumber"))
        {
            if (auto n = parse_uint(entry.value)) out.vendorNumber = static_cast<uint32_t>(*n);
        }
        else if (iequals(entry.key, "ProductNumber"))
        {
            if (auto n = parse_uint(entry.value)) out.productNumber = static_cast<uint32_t>(*n);
        }
        else if (iequals(entry.key, "RevisionNumber"))
        {
            if (auto n = parse_uint(entry.value)) out.revisionNumber = static_cast<uint32_t>(*n);
        }
        else if (iequals(entry.key, "NrOfRXPDO"))
        {
            if (auto n = parse_uint(entry.value)) out.nrOfRxPdo = static_cast<uint8_t>(*n);
        }
        else if (iequals(entry.key, "NrOfTXPDO"))
        {
            if (auto n = parse_uint(entry.value)) out.nrOfTxPdo = static_cast<uint8_t>(*n);
        }
        else if (iequals(entry.key, "LSS_Supported")) out.lssSupported = parse_bool(entry.value);
        else if (iequals(entry.key, "SimpleBootUpMaster"))
        {
            out.simpleBootUpMaster = parse_bool(entry.value);
        }
        else if (iequals(entry.key, "SimpleBootUpSlave"))
        {
            out.simpleBootUpSlave = parse_bool(entry.value);
        }
        else if (iequals(entry.key, "DynamicChannelsSupported"))
        {
            out.dynamicChannelsSupported = parse_bool(entry.value);
        }
        else if (iequals(entry.key, "GroupMessaging"))
        {
            out.groupMessaging = parse_bool(entry.value);
        }
        else if (iequals(entry.key, "Granularity"))
        {
            if (auto n = parse_uint(entry.value)) out.granularity = static_cast<uint8_t>(*n);
        }
        else if (iequals(entry.key, "CompactPDO"))
        {
            if (auto n = parse_uint(entry.value)) out.compactPdo = static_cast<uint32_t>(*n);
        }
        else
        {
            // Absent means "not declared", which the file distinguishes from
            // `BaudRate_10=0` meaning "declared unsupported".
            for (uint32_t rate : kBitrates)
            {
                if (iequals(entry.key, message("BaudRate_", rate)))
                {
                    out.supportedBitrates[rate] = parse_bool(entry.value);
                    break;
                }
            }
        }
    }
}

// `[Comments]` and the three object-list sections share a shape: a count key
// followed by numbered entries. The count is checked against what is actually
// there, because a stale count is a common hand-edit mistake and a silent one.
template <typename Consume>
constexpr void read_numbered_list(const std::vector<Entry>& entries, std::string_view countKey,
                                  std::string_view prefix, DiagnosticSink& diagnostics,
                                  Consume consume)
{
    size_t found = 0;
    for (const auto& entry : entries)
    {
        if (iequals(entry.key, countKey))
        {
            continue;
        }
        if (!prefix.empty()
            && (entry.key.size() == prefix.size() || !istarts_with(entry.key, prefix)))
        {
            continue;
        }
        consume(entry);
        ++found;
    }

    const Entry* count = find(entries, countKey);
    if (count != nullptr)
    {
        auto declared = parse_uint(count->value);
        if (declared.has_value() && *declared != found)
        {
            diagnostics.error(count->position,
                              message(countKey, "=", *declared, " but ", found,
                                      " entries are present"));
        }
    }
}

constexpr void read_object_list(const std::vector<Entry>& entries, std::vector<uint16_t>& out,
                                DiagnosticSink& diagnostics)
{
    read_numbered_list(entries, "SupportedObjects", "", diagnostics,
                       [&](const Entry& entry)
                       {
                           auto index = parse_uint(entry.value);
                           if (!index.has_value() || *index > 0xFFFF)
                           {
                               diagnostics.error(entry.position,
                                                 message("'", entry.value,
                                                         "' is not an object index"));
                               return;
                           }
                           out.push_back(static_cast<uint16_t>(*index));
                       });
}

} // namespace detail

// See parse_eds() and validate() in eds_parser.h.
template <typename Storage>
constexpr BasicParseResult<Storage> read(std::string_view text)
{
    using Text = typename Storage::Text;
    using text_parse::message;

    BasicParseResult<Storage> result;
    detail::DiagnosticSink diagnostics(result.diagnostics);
    const std::vector<detail::Section> document = detail::read_sections(text, diagnostics);

    // Sections are applied in file order, but a subN section may precede its
    // parent object section in a malformed file. Creating the parent lazily
    // here and stamping its index means such a file yields a correctly-indexed
    // object rather than one silently indexed 0.
    auto object_for = [&](uint16_t index) -> BasicObject<Storage>&
    {
        BasicObject<Storage>& object = result.od.objects[index];
        object.index = index;
        return object;
    };

    text_parse::FlatMap<std::string_view, bool> seenSections;

    for (const auto& section : document)
    {
        const std::string_view name = section.name;
        const std::vector<detail::Entry>& entries = section.entries;
        if (std::exchange(seenSections[name], true))
        {
            diagnostics.error(section.position, message("duplicate section [", name, "]"));
        }

        const detail::SectionId id = detail::classify_section(name);

        switch (id.kind)
        {
        case detail::SectionKind::FileInfo:
            detail::read_file_info(entries, result.od.fileInfo);
            break;

        case detail::SectionKind::DeviceInfo:
            detail::read_device_info(entries, result.od.deviceInfo);
            break;

        case detail::SectionKind::Comments:
            detail::read_numbered_list(entries, "Lines", "Line", diagnostics,
                               [&](const detail::Entry& entry)
                               { result.od.comments.push_back(Text(entry.value)); });
            break;

        case detail::SectionKind::DummyUsage:
            for (const auto& entry : entries)
            {
                // Keys are `Dummy0001`..`Dummy0007`: the data type index the
                // device will accept as a PDO mapping placeholder.
                if (text_parse::istarts_with(entry.key, "Dummy"))
                {
                    if (auto type = text_parse::parse_unsigned(entry.key.substr(5), 16))
                    {
                        result.od.dummyUsage[static_cast<uint16_t>(*type)]
                            = detail::parse_bool(entry.value);
                    }
                }
            }
            break;

        case detail::SectionKind::MandatoryObjects:
            detail::read_object_list(entries, result.od.mandatoryObjects, diagnostics);
            break;

        case detail::SectionKind::OptionalObjects:
            detail::read_object_list(entries, result.od.optionalObjects, diagnostics);
            break;

        case detail::SectionKind::ManufacturerObjects:
            detail::read_object_list(entries, result.od.manufacturerObjects, diagnostics);
            break;

        case detail::SectionKind::Object:
        {
            BasicObject<Storage>& object = object_for(id.index);

            BasicSubObject<Text> body;
            body.subIndex = 0;
            detail::read_entry_body(entries, body, diagnostics);

            object.parameterName = body.parameterName;
            object.objectCode = body.objectCode;
            object.objFlags = body.objFlags;

            if (const detail::Entry* subNumber = detail::find(entries, "SubNumber"))
            {
                if (auto n = detail::parse_uint(subNumber->value))
                {
                    object.declaredSubNumber = static_cast<uint8_t>(*n);
                }
                else
                {
                    diagnostics.error(subNumber->position,
                                      message("SubNumber is not a number: '", subNumber->value,
                                              "'"));
                }
            }

            // A VAR carries its value in the object section itself. Storing it
            // at sub 0 means get(index, 0) answers for VAR and ARRAY alike.
            if (object.objectCode == ObjectCode::Var)
            {
                object.subs[0] = std::move(body);
            }
            break;
        }

        case detail::SectionKind::SubObject:
        {
            BasicObject<Storage>& object = object_for(id.index);
            BasicSubObject<Text> body;
            body.subIndex = id.sub;
            detail::read_entry_body(entries, body, diagnostics);
            object.subs[id.sub] = std::move(body);
            break;
        }

        case detail::SectionKind::KnownIgnored:
            break;

        case detail::SectionKind::Unknown:
            diagnostics.warn(section.position,
                             message("unrecognised section [", name, "]; ignored"));
            break;
        }
    }

    // Lines were checked in one pass and their meaning in another; report the
    // two in the order they are in the file. By insertion because it is stable,
    // and std::stable_sort is not constexpr.
    auto& found = result.diagnostics;
    for (auto it = found.begin(); it != found.end(); ++it)
    {
        const auto place = std::ranges::upper_bound(found.begin(), it, it->line, {},
                                                    &Diagnostic::line);
        std::rotate(place, it, it + 1);
    }
    return result;
}

template <typename Storage>
constexpr std::vector<Diagnostic> validate(const BasicObjectDictionary<Storage>& od)
{
    using text_parse::Hex;
    using text_parse::message;

    std::vector<Diagnostic> out;
    auto report = [&](Severity severity, std::string text)
    { out.push_back(Diagnostic { severity, 0, 0, std::move(text) }); };

    // --- CiA 301 floor -----------------------------------------------------
    // The only objects a conforming device must implement. There is no profile
    // inheritance, so everything else has to be declared explicitly and their
    // absence is the file's statement, not an omission to be filled in.
    for (uint16_t index : { uint16_t { 0x1000 }, uint16_t { 0x1001 }, uint16_t { 0x1018 } })
    {
        if (od.get(index) == nullptr)
        {
            report(Severity::Error,
                   message("mandatory object 0x", Hex { index, 4 },
                           " is missing from the file"));
        }
    }

    // --- declared vs present, in both directions ---------------------------
    text_parse::FlatMap<uint16_t, bool> declared;
    for (const auto* list : { &od.mandatoryObjects, &od.optionalObjects, &od.manufacturerObjects })
    {
        for (uint16_t index : *list)
        {
            declared[index] = true;
            if (od.get(index) == nullptr)
            {
                report(Severity::Error,
                       message("0x", Hex { index, 4 }, " is listed as supported but has no [",
                               Hex { index, 4 }, "] section"));
            }
        }
    }
    for (const auto& [index, object] : od.objects)
    {
        if (!declared.contains(index))
        {
            report(Severity::Error,
                   message("[", Hex { index, 4 }, "] '", object.parameterName,
                           "' is present but not listed in MandatoryObjects, OptionalObjects or ManufacturerObjects"));
        }
    }

    for (const auto& [index, object] : od.objects)
    {
        const bool isVar = object.objectCode == ObjectCode::Var;

        // --- SubNumber against reality -------------------------------------
        // A VAR has no subN sections; its `subs` holds the synthetic sub 0.
        if (!isVar && object.declaredSubNumber.has_value())
        {
            if (*object.declaredSubNumber != object.subs.size())
            {
                report(Severity::Error,
                       message("[", Hex { index, 4 }, "] SubNumber=",
                               *object.declaredSubNumber, " but ", object.subs.size(),
                               " sub-sections are present"));
            }
        }

        // --- sub 0 "number of entries" against reality ---------------------
        if (!isVar)
        {
            const auto* countEntry = od.get(index, 0);
            if (countEntry == nullptr)
            {
                report(Severity::Error,
                       message("[", Hex { index, 4 }, "] is an ",
                               object.objectCode == ObjectCode::Array ? "ARRAY" : "RECORD",
                               " but has no sub 0 entry count"));
            }
            else if (countEntry->defaultValue.has_value())
            {
                if (const auto* declaredCount
                    = std::get_if<uint64_t>(&*countEntry->defaultValue))
                {
                    // sub 0 counts the entries excluding itself. The highest
                    // sub-index is the more useful reading for a sparse object
                    // like 0x1800, which skips sub 4.
                    const uint8_t highest = (object.subs.end() - 1)->first;
                    const size_t present = object.subs.size() - 1;
                    if (*declaredCount != present && *declaredCount != highest)
                    {
                        report(Severity::Error,
                               message("[", Hex { index, 4 }, "sub0]=", *declaredCount,
                                       " matches neither the ", present,
                                       " entries present nor the highest sub-index ", highest));
                    }
                }
            }
        }

        // --- defaults inside their own limits ------------------------------
        for (const auto& [sub, entry] : object.subs)
        {
            if (!entry.defaultValue.has_value())
            {
                continue;
            }
            // A $NODEID default is only a number once a node ID is chosen, and
            // COB-ID limits are not expressed in the file anyway.
            const auto* number = std::get_if<uint64_t>(&*entry.defaultValue);
            if (number == nullptr)
            {
                continue;
            }
            const int64_t value = static_cast<int64_t>(*number);
            if (entry.lowLimit.has_value() && value < *entry.lowLimit)
            {
                report(Severity::Error,
                       message("[", Hex { index, 4 }, "sub", Hex { sub }, "] DefaultValue ",
                               value, " is below LowLimit ", *entry.lowLimit));
            }
            if (entry.highLimit.has_value() && value > *entry.highLimit)
            {
                report(Severity::Error,
                       message("[", Hex { index, 4 }, "sub", Hex { sub }, "] DefaultValue ",
                               value, " is above HighLimit ", *entry.highLimit));
            }
            if (entry.lowLimit.has_value() && entry.highLimit.has_value()
                && *entry.lowLimit > *entry.highLimit)
            {
                report(Severity::Error,
                       message("[", Hex { index, 4 }, "sub", Hex { sub }, "] LowLimit ",
                               *entry.lowLimit, " is above HighLimit ", *entry.highLimit));
            }
        }
    }

    // --- PDO mappings ------------------------------------------------------
    for (const auto& [index, object] : od.objects)
    {
        if (!is_pdo_mapping_index(index))
        {
            continue;
        }
        (void)object;

        auto mapping = read_pdo_mapping(od, index);
        for (const auto& problem : mapping.problems)
        {
            report(Severity::Error, problem);
        }
        if (mapping.totalBits > 64)
        {
            report(Severity::Error,
                   message("[", Hex { index, 4 }, "] maps ", mapping.totalBits,
                           " bits; a CAN frame holds 64"));
        }
    }

    return out;
}

} // namespace eds
} // namespace canopen

#endif // CANOPEN_EDS_READER_H
