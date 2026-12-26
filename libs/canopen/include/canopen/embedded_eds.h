// SPDX-License-Identifier: GPL-3.0-or-later
//
// An EDS read by the compiler. Put the file in an array with #embed:
//
//     inline constexpr char kFile[] = {
//     #embed "device.eds"
//     };
//     inline constexpr const auto& kDevice = canopen::embedded_eds<kFile>;
//
//     static_assert(kDevice.at(0x1017, 0).dataType == canopen::DataType::Unsigned16);
//
// kDevice is a BasicObjectDictionary, so get(), defaultValue() and
// read_pdo_mapping() all work on it, at compile time or not. A file with
// anything wrong in it does not compile, and the error gives the line.
//
// Every translation unit that names the dictionary reads the file again, at a
// few seconds each under clang. Keep it to one or two.
#ifndef CANOPEN_EMBEDDED_EDS_H
#define CANOPEN_EMBEDDED_EDS_H

#include "canopen/eds_reader.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <string_view>
#include <utility>

namespace canopen
{

namespace eds
{

// Everything wrong with a file, reading and validating both, or nothing.
// Warnings count: this is as strict as canopen_code_gen --strict, and for the
// same reason.
constexpr text_parse::StaticMessage problems_in(std::string_view text)
{
    const auto parsed = read<BorrowedStorage>(text);
    text_parse::StaticMessage out;
    for (const auto& list : { parsed.diagnostics, validate(parsed.od) })
    {
        for (const Diagnostic& diagnostic : list)
        {
            out.append(out.size() == 0 ? "" : "; ");
            out.append(to_string(diagnostic));
        }
    }
    return out;
}

namespace detail
{

template <const auto& File>
struct Embedded
{
    // Without the terminator, when File is a string literal and not an #embed.
    static constexpr std::string_view text {
        std::data(File),
        std::size(File) - (std::size(File) != 0 && std::data(File)[std::size(File) - 1] == '\0')
    };

    // The file is read twice: once for how big the arrays have to be, and once
    // to fill them.
    struct Sizes
    {
        size_t objects { 0 };
        size_t subs { 0 };
        size_t mandatory { 0 };
        size_t optional { 0 };
        size_t manufacturer { 0 };
        size_t dummies { 0 };
        size_t comments { 0 };
    };

    static constexpr Sizes sizes = []
    {
        const auto od = read<BorrowedStorage>(text).od;
        Sizes out { od.objects.size(),
                    0,
                    od.mandatoryObjects.size(),
                    od.optionalObjects.size(),
                    od.manufacturerObjects.size(),
                    od.dummyUsage.size(),
                    od.comments.size() };
        for (const auto& [index, object] : od.objects)
        {
            out.subs += object.subs.size();
        }
        return out;
    }();

    using Object = BasicObject<EmbeddedStorage>;
    using SubObject = BasicSubObject<std::string_view>;

    struct Arrays
    {
        BasicFileInfo<std::string_view> fileInfo;
        BasicDeviceInfo<std::string_view> deviceInfo;
        // `subs` left empty: it has to point at an array that already exists.
        std::array<std::pair<uint16_t, Object>, sizes.objects> objects {};
        std::array<size_t, sizes.objects> subCounts {};
        std::array<std::pair<uint8_t, SubObject>, sizes.subs> subs {};
        std::array<uint16_t, sizes.mandatory> mandatory {};
        std::array<uint16_t, sizes.optional> optional {};
        std::array<uint16_t, sizes.manufacturer> manufacturer {};
        std::array<std::pair<uint16_t, bool>, sizes.dummies> dummies {};
        std::array<std::string_view, sizes.comments> comments {};
    };

    static constexpr Arrays arrays = []
    {
        const auto od = read<BorrowedStorage>(text).od;
        Arrays out;
        out.fileInfo = od.fileInfo;
        out.deviceInfo = od.deviceInfo;

        size_t objects = 0;
        auto sub = out.subs.begin();
        for (const auto& [index, object] : od.objects)
        {
            out.objects[objects] = { index, Object { object.index, object.parameterName,
                                                     object.objectCode, object.declaredSubNumber,
                                                     object.objFlags, {} } };
            out.subCounts[objects] = object.subs.size();
            sub = std::ranges::copy(object.subs, sub).out;
            ++objects;
        }
        std::ranges::copy(od.mandatoryObjects, out.mandatory.begin());
        std::ranges::copy(od.optionalObjects, out.optional.begin());
        std::ranges::copy(od.manufacturerObjects, out.manufacturer.begin());
        std::ranges::copy(od.dummyUsage, out.dummies.begin());
        std::ranges::copy(od.comments, out.comments.begin());
        return out;
    }();

    static constexpr auto objects = []
    {
        auto out = arrays.objects;
        size_t first = 0;
        for (size_t i = 0; i < out.size(); ++i)
        {
            out[i].second.subs = decltype(Object::subs)(
                std::span(arrays.subs).subspan(first, arrays.subCounts[i]));
            first += arrays.subCounts[i];
        }
        return out;
    }();

    static constexpr BasicObjectDictionary<EmbeddedStorage> dictionary {
        arrays.fileInfo,
        arrays.deviceInfo,
        decltype(BasicObjectDictionary<EmbeddedStorage>::objects)(objects),
        arrays.mandatory,
        arrays.optional,
        arrays.manufacturer,
        decltype(BasicObjectDictionary<EmbeddedStorage>::dummyUsage)(arrays.dummies),
        arrays.comments,
    };

    static constexpr text_parse::StaticMessage problems = problems_in(text);

    // A computed message is C++26. Both compilers take it in C++23 and say so.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wc++26-extensions"
    static_assert(problems.size() == 0, problems);
#pragma GCC diagnostic pop
};

} // namespace detail
} // namespace eds

template <const auto& File>
inline constexpr const BasicObjectDictionary<EmbeddedStorage>& embedded_eds
    = eds::detail::Embedded<File>::dictionary;

} // namespace canopen

#endif // CANOPEN_EMBEDDED_EDS_H
