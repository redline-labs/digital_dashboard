// The stored configuration: every codec both ways, what does not fit, and damage.
#include <random>
#include <string>

#include "mctest/test.h"
#include "pdm_config/image.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"

using namespace pdm_config;

namespace
{

using Bytes = std::vector<uint8_t>;

bool refuses(std::span<const uint8_t> block)
{
    try
    {
        (void)stored_pdm_file(block);
    }
    catch (const ConfigError&)
    {
        return true;
    }
    return false;
}

} // namespace

TEST(stored_every_codec_round_trips)
{
    std::mt19937 random(1); // NOLINT: the same bytes every time
    // Past 64 KiB and past 128 KiB the checksum covers only parts.
    for (const size_t size : { size_t { 0 }, size_t { 1 }, size_t { 300 }, size_t { 0xFFFF }, size_t { 0x10000 }, size_t { 0x1FFFF }, size_t { 0x31234 } })
    {
        Bytes raw(size);
        for (size_t i = 0; i < size; ++i)
        {
            // Compressible enough for the length field, and not trivially so.
            raw[i] = i % 64 == 0 ? static_cast<uint8_t>(random()) : static_cast<uint8_t>(i % 7);
        }
        for (const Codec codec : kCodecs)
        {
            const Bytes block = pack_block(codec, raw);
            mctest::check(unpack_block(block) == raw, std::string(to_string(codec)) + " of " + std::to_string(size));
            CHECK(block_codec(block) == codec);
            CHECK_EQ(stored_length(block), block.size());
            // Flash goes on behind it.
            Bytes more = block;
            more.insert(more.end(), 100, 0xFF);
            CHECK(unpack_block(more) == raw);
        }
    }
}

TEST(stored_keeps_the_smallest)
{
    const Configuration c;
    const Compiled compiled = compile(c);
    const std::string file = write_pdm(c);
    const Stored stored = store(compiled, file, 20000);
    CHECK(stored.complete);
    CHECK_EQ(stored_pdm_file(stored.block), file);
    for (const Codec codec : kCodecs)
    {
        CHECK(stored.block.size() <= pack_block(codec, unpack_block(stored.block)).size());
    }
}

TEST(stored_leaves_out_what_does_not_fit)
{
    const Configuration c;
    const Compiled compiled = compile(c);
    const std::string file = write_pdm(c);
    const size_t full = store(compiled, file, 20000).block.size();

    CHECK(store(compiled, file, full).complete);
    const Stored map_only = store(compiled, file, full - 1);
    CHECK(!map_only.complete);
    CHECK(!map_only.block.empty());
    CHECK_EQ(stored_pdm_file(map_only.block), "");
    const Stored nothing = store(compiled, file, map_only.block.size() - 1);
    CHECK(!nothing.complete);
    CHECK(nothing.block.empty());
}

TEST(stored_every_damaged_byte_is_noticed)
{
    const Configuration c;
    const Compiled compiled = compile(c);
    const Bytes map = channel_map(compiled.channels);
    Bytes raw { 3, 0, static_cast<uint8_t>(map.size()), static_cast<uint8_t>(map.size() >> 8) };
    raw.insert(raw.end(), map.begin(), map.end());
    const std::string file = "<Container/>";
    raw.insert(raw.end(), file.begin(), file.end());
    for (const Codec codec : kCodecs)
    {
        const Bytes block = pack_block(codec, raw);
        CHECK_EQ(stored_pdm_file(block), file);
        size_t unnoticed = 0;
        for (size_t i = 0; i < block.size(); ++i)
        {
            Bytes bad = block;
            bad[i] ^= 0x41;
            try
            {
                // A codec's unused trailing bits may change without changing what
                // comes out; anything that reads differently has to be caught.
                unnoticed += unpack_block(bad) != raw ? 1u : 0u;
            }
            catch (const ConfigError&)
            {
            }
        }
        mctest::check(unnoticed == 0, std::string(to_string(codec)) + ": damage that reads as something else");
        for (size_t n = 0; n < block.size(); n += 7)
        {
            CHECK(refuses(std::span(block).first(n)));
        }
    }
}

TEST(stored_refuses_what_is_not_one)
{
    CHECK(refuses({}));
    CHECK(refuses(Bytes(100, 0xFF)));
    CHECK(refuses(Bytes(100, 0x00)));
    CHECK(refuses(pack_block(Codec::Lzma, Bytes { 2, 0, 0, 0 })));          // another type
    CHECK(refuses(pack_block(Codec::Lzma, Bytes { 3, 0, 9, 0, 1, 2 })));    // a map longer than the data
    CHECK(refuses(pack_block(Codec::Ppmd, Bytes { 3 })));
}
