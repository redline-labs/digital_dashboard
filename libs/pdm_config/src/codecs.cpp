// SPDX-License-Identifier: GPL-3.0-or-later
#include "codecs.h"

#include <cstdlib>
#include <memory>
#include <new>

#include "LzmaDec.h"
#include "LzmaEnc.h"
#include "Ppmd7.h"
#include "bzlib.h"

namespace pdm_config::codecs
{

namespace
{

void* allocate(ISzAllocPtr, size_t size)
{
    return std::malloc(size);
}
void release(ISzAllocPtr, void* address)
{
    std::free(address);
}
constexpr ISzAlloc kAllocator { allocate, release };

[[noreturn]] void damaged()
{
    throw ConfigError("the stored configuration is damaged");
}

// --- LZMA ----------------------------------------------------------------------

// PDM Manager's dictionary, whatever the size of the data.
constexpr uint32_t kDictionary = uint32_t { 1 } << 24;

Stream lzma_compress(std::span<const uint8_t> raw)
{
    Stream best;
    // The longest match worth looking for. More is not always smaller.
    for (const int fast_bytes : { 32, 64, 273 })
    {
        CLzmaEncProps props;
        LzmaEncProps_Init(&props);
        props.level = 9;
        props.dictSize = kDictionary;
        // Keeps the encoder from noting a smaller dictionary in the properties.
        props.reduceSize = kDictionary;
        props.lc = 3;
        props.lp = 0;
        props.pb = 2;
        props.fb = fast_bytes;
        props.numThreads = 1;

        Stream stream;
        stream.properties.resize(LZMA_PROPS_SIZE);
        stream.body.resize(raw.size() + raw.size() / 2 + 1024);
        SizeT size = stream.body.size();
        SizeT properties = stream.properties.size();
        // No end marker: PDM Manager refuses a stream that has one.
        if (LzmaEncode(stream.body.data(), &size, raw.data(), raw.size(), &props, stream.properties.data(), &properties,
                0, nullptr, &kAllocator, &kAllocator) != SZ_OK)
        {
            throw std::bad_alloc(); // the only way it can fail with room to spare
        }
        stream.body.resize(size);
        if (best.body.empty() || size < best.body.size())
        {
            best = std::move(stream);
        }
    }
    return best;
}

std::vector<uint8_t> lzma_decompress(std::span<const uint8_t> properties, std::span<const uint8_t> body, size_t size)
{
    std::vector<uint8_t> raw(size);
    SizeT written = size;
    SizeT read = body.size();
    ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
    const SRes result = LzmaDecode(raw.data(), &written, body.data(), &read, properties.data(),
        static_cast<unsigned>(properties.size()), LZMA_FINISH_ANY, &status, &kAllocator);
    if (result != SZ_OK || written != size)
    {
        damaged();
    }
    return raw;
}

// --- PPMd ----------------------------------------------------------------------

// What PDM Manager uses.
constexpr uint8_t kOrder = 6;
constexpr uint32_t kMemory = uint32_t { 1 } << 24;
// A damaged header must not ask for gigabytes.
constexpr uint32_t kMostMemory = uint32_t { 1 } << 28;

class Ppmd
{
public:
    Ppmd(unsigned order, uint32_t memory)
    {
        Ppmd7_Construct(&model);
        if (Ppmd7_Alloc(&model, memory, &kAllocator) == 0)
        {
            throw std::bad_alloc();
        }
        Ppmd7_Init(&model, order);
    }
    ~Ppmd()
    {
        Ppmd7_Free(&model, &kAllocator);
    }
    Ppmd(const Ppmd&) = delete;
    Ppmd& operator=(const Ppmd&) = delete;

    CPpmd7 model {};
};

struct ByteSink
{
    IByteOut callbacks; // first: the library hands back a pointer to it
    std::vector<uint8_t>* out;
};

struct ByteSource
{
    IByteIn callbacks; // as above
    std::span<const uint8_t> in;
    size_t at;
    bool overrun;
};

Stream ppmd_compress(std::span<const uint8_t> raw)
{
    Stream stream;
    stream.properties = { kOrder, static_cast<uint8_t>(kMemory), static_cast<uint8_t>(kMemory >> 8),
        static_cast<uint8_t>(kMemory >> 16), static_cast<uint8_t>(kMemory >> 24) };
    ByteSink sink { .callbacks = { [](IByteOutPtr self, Byte byte) {
                        reinterpret_cast<const ByteSink*>(self)->out->push_back(byte);
                    } },
        .out = &stream.body };
    const auto ppmd = std::make_unique<Ppmd>(kOrder, kMemory);
    ppmd->model.rc.enc.Stream = &sink.callbacks;
    Ppmd7z_Init_RangeEnc(&ppmd->model);
    Ppmd7z_EncodeSymbols(&ppmd->model, raw.data(), raw.data() + raw.size());
    Ppmd7z_Flush_RangeEnc(&ppmd->model);
    return stream;
}

std::vector<uint8_t> ppmd_decompress(std::span<const uint8_t> properties, std::span<const uint8_t> body, size_t size)
{
    if (properties.size() != 5)
    {
        damaged();
    }
    const unsigned order = properties[0];
    const uint32_t memory = properties[1] | (uint32_t { properties[2] } << 8) | (uint32_t { properties[3] } << 16) |
                            (uint32_t { properties[4] } << 24);
    if (order < PPMD7_MIN_ORDER || order > PPMD7_MAX_ORDER || memory < PPMD7_MIN_MEM_SIZE || memory > kMostMemory)
    {
        damaged();
    }
    ByteSource source { .callbacks = { [](IByteInPtr self) -> Byte {
                            // The library's pointer is const; the source behind it is ours.
                            auto* from = const_cast<ByteSource*>(reinterpret_cast<const ByteSource*>(self));
                            if (from->at == from->in.size())
                            {
                                from->overrun = true;
                                return 0;
                            }
                            return from->in[from->at++];
                        } },
        .in = body,
        .at = 0,
        .overrun = false };
    const auto ppmd = std::make_unique<Ppmd>(order, memory);
    ppmd->model.rc.dec.Stream = &source.callbacks;
    if (Ppmd7z_RangeDec_Init(&ppmd->model.rc.dec) == 0)
    {
        damaged();
    }
    std::vector<uint8_t> raw;
    raw.reserve(size);
    while (raw.size() < size)
    {
        const int symbol = Ppmd7z_DecodeSymbol(&ppmd->model);
        if (symbol < 0 || source.overrun)
        {
            damaged();
        }
        raw.push_back(static_cast<uint8_t>(symbol));
    }
    return raw;
}

// --- bzip2 ---------------------------------------------------------------------

Stream bzip2_compress(std::span<const uint8_t> raw)
{
    Stream stream;
    // The library's own bound for data that does not compress.
    stream.body.resize(raw.size() + raw.size() / 100 + 600);
    unsigned size = static_cast<unsigned>(stream.body.size());
    // The API takes the source as non-const and does not write to it. It refuses a
    // null one, which is what an empty vector has.
    char nothing = 0;
    char* source = raw.empty() ? &nothing : const_cast<char*>(reinterpret_cast<const char*>(raw.data()));
    if (BZ2_bzBuffToBuffCompress(reinterpret_cast<char*>(stream.body.data()), &size, source,
            static_cast<unsigned>(raw.size()), 9, 0, 0) != BZ_OK)
    {
        throw std::bad_alloc();
    }
    stream.body.resize(size);
    return stream;
}

std::vector<uint8_t> bzip2_decompress(std::span<const uint8_t> body, size_t size)
{
    std::vector<uint8_t> raw(size + 1); // never null, and one byte too many is noticed
    unsigned written = static_cast<unsigned>(raw.size());
    char* source = const_cast<char*>(reinterpret_cast<const char*>(body.data()));
    if (BZ2_bzBuffToBuffDecompress(reinterpret_cast<char*>(raw.data()), &written, source,
            static_cast<unsigned>(body.size()), 0, 0) != BZ_OK ||
        written != size)
    {
        damaged();
    }
    raw.pop_back();
    return raw;
}

} // namespace

Stream compress(Codec codec, std::span<const uint8_t> raw)
{
    switch (codec)
    {
    case Codec::Lzma:
        return lzma_compress(raw);
    case Codec::Ppmd:
        return ppmd_compress(raw);
    case Codec::Bzip2:
        return bzip2_compress(raw);
    }
    damaged();
}

std::vector<uint8_t> decompress(
    Codec codec, std::span<const uint8_t> properties, std::span<const uint8_t> body, size_t size)
{
    switch (codec)
    {
    case Codec::Lzma:
        return lzma_decompress(properties, body, size);
    case Codec::Ppmd:
        return ppmd_decompress(properties, body, size);
    case Codec::Bzip2:
        return bzip2_decompress(body, size);
    }
    damaged();
}

} // namespace pdm_config::codecs
