// SPDX-License-Identifier: GPL-3.0-or-later
//
// The EDS as the compiler read it: against the Grayhill manual, against what
// canopen_code_gen made of the same file, and against the run-time reader.
#include "canopen/eds_parser.h"
#include "canopen_grayhill_helpers.h"
#include "grayhill_eds.h"
#include "grayhill_eds_constexpr.h"

#include "mctest/test.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <variant>

namespace
{

using canopen::DataType;
using grayhill_eds::kDevice;

constexpr uint8_t kFactoryNodeId = 0x0A;

constexpr uint32_t cobid(uint16_t index, uint8_t nodeId)
{
    return static_cast<uint32_t>(kDevice.defaultValue(index, 1, nodeId).value() & 0x1FFFFFFF);
}

// Indices are hexadecimal, a hex letter does not lose the section, and what is
// not in the file is not in the dictionary.
static_assert(kDevice.at(0x1017, 0).dataType == DataType::Unsigned16);
static_assert(kDevice.at(0x1017, 0).access == canopen::AccessType::RW);
static_assert(kDevice.get(0x1A00) != nullptr && kDevice.get(1018) == nullptr);
static_assert(kDevice.get(0x1017, 1) == nullptr);
static_assert(kDevice.defaultValue(0x1000, 0, 0) == 0x000B0191);
static_assert(kDevice.at(0x2010, 2).lowLimit == 64 && kDevice.at(0x2010, 2).highLimit == 255);
static_assert(!kDevice.deviceInfo.supportedBitrates.at(10));
static_assert(kDevice.deviceInfo.supportedBitrates.at(1000));

// The manual's Table 1, at the factory node ID.
static_assert(cobid(0x1800, kFactoryNodeId) == 0x18A);
static_assert(cobid(0x1400, kFactoryNodeId) == 0x20A);
static_assert(cobid(0x1401, kFactoryNodeId) == 0x30A);

static_assert(canopen::read_pdo_mapping(kDevice, 0x1600).entries.size() == 8);
static_assert(canopen::read_pdo_mapping(kDevice, 0x1601).entries[1].bitOffset == 16);

// The generated header agrees; so do its COB-IDs, which are checked below
// because its functions are not constexpr.
static_assert(canopen_grayhill::VENDOR_ID == kDevice.deviceInfo.vendorNumber);
static_assert(canopen_grayhill::PRODUCT_CODE == kDevice.deviceInfo.productNumber);
static_assert(canopen_grayhill::LSS_SUPPORTED == kDevice.deviceInfo.lssSupported);
static_assert(canopen_grayhill::TPDO1_LENGTH
              == canopen::read_pdo_mapping(kDevice, 0x1A00).lengthBytes());
static_assert(canopen_grayhill::RPDO1_LENGTH
              == canopen::read_pdo_mapping(kDevice, 0x1600).lengthBytes());
static_assert(canopen_grayhill::RPDO2_LENGTH
              == canopen::read_pdo_mapping(kDevice, 0x1601).lengthBytes());

// What a bad file is refused with. The build stops on exactly this text.
constexpr bool refused_for(std::string_view file, std::string_view reason)
{
    const auto problems = canopen::eds::problems_in(file);
    return std::string_view(problems.data(), problems.size()).contains(reason);
}
static_assert(canopen::eds::problems_in({ grayhill_eds::kFile, sizeof grayhill_eds::kFile }).size()
              == 0);
static_assert(refused_for("[1000]\nParameterName=x\nnot an entry\n",
                          "3:1: error: expected 'key=value', got 'not an entry'"));
// A warning is enough,
static_assert(refused_for("[Wat]\n", "1:1: warning: unrecognised section [Wat]"));
// and so is a file that reads but contradicts itself.
static_assert(refused_for("", "error: mandatory object 0x1000 is missing"));

template <typename Value>
std::string describe(const Value& value)
{
    if (!value.has_value())
    {
        return "none";
    }
    if (const auto* number = std::get_if<uint64_t>(&*value))
    {
        return "u" + std::to_string(*number);
    }
    if (const auto* number = std::get_if<int64_t>(&*value))
    {
        return "i" + std::to_string(*number);
    }
    if (const auto* expr = std::get_if<canopen::NodeIdExpr>(&*value))
    {
        return "node" + std::to_string(expr->constant);
    }
    if (const auto* text = std::get_if<3>(&*value))
    {
        return "t" + std::string(*text);
    }
    return "empty";
}

TEST(generated_cobids_match)
{
    CHECK_EQ(canopen_grayhill::cobid_tpdo1(0x0B), cobid(0x1800, 0x0B));
    CHECK_EQ(canopen_grayhill::cobid_rpdo1(0x0B), cobid(0x1400, 0x0B));
    CHECK_EQ(canopen_grayhill::cobid_rpdo2(0x0B), cobid(0x1401, 0x0B));
}

TEST(matches_the_run_time_reader)
{
    const canopen::ObjectDictionary od = grayhill_eds::dictionary();

    CHECK(kDevice.fileInfo.fileName == od.fileInfo.fileName);
    CHECK(kDevice.deviceInfo.productName == od.deviceInfo.productName);
    CHECK(std::ranges::equal(kDevice.deviceInfo.supportedBitrates,
                             od.deviceInfo.supportedBitrates));
    CHECK(std::ranges::equal(kDevice.mandatoryObjects, od.mandatoryObjects));
    CHECK(std::ranges::equal(kDevice.optionalObjects, od.optionalObjects));
    CHECK(std::ranges::equal(kDevice.manufacturerObjects, od.manufacturerObjects));
    CHECK(std::ranges::equal(kDevice.dummyUsage, od.dummyUsage));
    CHECK(std::ranges::equal(kDevice.comments, od.comments));

    CHECK_EQ(kDevice.objects.size(), od.objects.size());
    CHECK(od.objects.size() > 20);
    for (const auto& [index, expected] : od.objects)
    {
        const auto* object = kDevice.get(index);
        CHECK(object != nullptr);
        if (object == nullptr)
        {
            continue;
        }
        CHECK(object->index == expected.index);
        CHECK(object->parameterName == expected.parameterName);
        CHECK(object->objectCode == expected.objectCode);
        CHECK(object->declaredSubNumber == expected.declaredSubNumber);
        CHECK(object->objFlags == expected.objFlags);
        CHECK_EQ(object->subs.size(), expected.subs.size());
        for (const auto& [sub, wanted] : expected.subs)
        {
            const auto* entry = kDevice.get(index, sub);
            CHECK(entry != nullptr);
            if (entry == nullptr)
            {
                continue;
            }
            CHECK(entry->subIndex == wanted.subIndex);
            CHECK(entry->parameterName == wanted.parameterName);
            CHECK(entry->objectCode == wanted.objectCode);
            CHECK(entry->dataType == wanted.dataType);
            CHECK(entry->access == wanted.access);
            CHECK(entry->lowLimit == wanted.lowLimit);
            CHECK(entry->highLimit == wanted.highLimit);
            CHECK(entry->pdoMappable == wanted.pdoMappable);
            CHECK(entry->objFlags == wanted.objFlags);
            CHECK_EQ(describe(entry->defaultValue), describe(wanted.defaultValue));
        }
    }
}

} // namespace
