// Against PDM Manager 1.9 itself: its image for each of 60 random configurations (as a SHA-256, or nothing where it
// refused), and configurations it compressed and stored, one or more for each codec.
#include <openssl/evp.h>
#include <zstd.h>

#include <array>
#include <fstream>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "mctest/test.h"
#include "pdm_config/compiler.h"
#include "pdm_config/image.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"

using namespace pdm_config;

namespace
{

const nlohmann::json& data()
{
    static const nlohmann::json loaded = [] {
        std::ifstream in(PDM_MANAGER_DATA, std::ios::binary);
        const std::string packed((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string text(ZSTD_getFrameContentSize(packed.data(), packed.size()), '\0');
        text.resize(ZSTD_decompress(text.data(), text.size(), packed.data(), packed.size()));
        return nlohmann::json::parse(text);
    }();
    return loaded;
}

std::string sha256(std::span<const uint8_t> bytes)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest {};
    unsigned size = 0;
    EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr);
    std::string out;
    for (unsigned i = 0; i < size; ++i)
    {
        constexpr std::string_view kHex = "0123456789abcdef";
        out += kHex[digest[i] >> 4];
        out += kHex[digest[i] & 15];
    }
    return out;
}

std::vector<uint8_t> from_base64(const std::string& text)
{
    std::vector<uint8_t> out(text.size() / 4 * 3);
    EVP_DecodeBlock(out.data(), reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()));
    out.resize(out.size() - (text.ends_with("==") ? 2 : text.ends_with("=") ? 1 : 0));
    return out;
}

// The image's hash, or "refused".
std::string outcome(const Configuration& configuration)
{
    try
    {
        return sha256(compile(configuration).image);
    }
    catch (const ConfigError&)
    {
        return "refused";
    }
}

} // namespace

TEST(pdm_manager_images_are_ours)
{
    CHECK_EQ(data()["images"].size(), 60);
    size_t refused = 0;
    for (const auto& one : data()["images"])
    {
        const std::string expected = one["sha256"].is_null() ? "refused" : one["sha256"].get<std::string>();
        refused += expected == "refused" ? 1u : 0u;
        mctest::check(outcome(parse_pdm(one["xml"].get<std::string>())) == expected, one["name"].get<std::string>() + ": the image");
    }
    CHECK_EQ(refused, 2);
}

TEST(pdm_manager_files_mean_the_same_once_written)
{
    for (const auto& one : data()["images"])
    {
        const Configuration c = parse_pdm(one["xml"].get<std::string>());
        const std::string written = write_pdm(c);
        const Configuration again = parse_pdm(written);
        mctest::check(again == c, one["name"].get<std::string>() + ": reading back what was written");
        CHECK_EQ(write_pdm(again), written);
    }
}

TEST(pdm_manager_stored_configurations_are_read_and_written_the_same)
{
    std::array<size_t, kCodecs.size()> seen {};
    for (const auto& one : data()["stored"])
    {
        const auto name = one["name"].get<std::string>();
        const std::vector<uint8_t> block = from_base64(one["blob"].get<std::string>());
        const std::string file = stored_pdm_file(block);
        mctest::check(file == one["xml"].get<std::string>(), name + ": the file inside");
        // PDM Manager wrote this file, so writing it must give it back.
        mctest::check(write_pdm(parse_pdm(file)) == file, name + ": written again");
        const Codec codec = block_codec(block);
        ++seen[std::to_underlying(codec)];

        // Ours may be smaller than PDM Manager's, but not much larger.
        const std::vector<uint8_t> raw = unpack_block(block);
        const std::vector<uint8_t> ours = pack_block(codec, raw);
        mctest::check(ours.size() <= block.size() + block.size() / 50, name + ": " + std::to_string(ours.size()) +
                                                                          " bytes, PDM Manager's " + std::to_string(block.size()));
        if (codec == Codec::Ppmd)
        {
            // No choices to make in this one: the same stream, byte for byte.
            mctest::check(ours == block, name + ": the block");
        }
    }
    for (const size_t count : seen)
    {
        CHECK(count >= 1);
    }
}

TEST(pdm_manager_configurations_survive_being_stored)
{
    size_t complete = 0;
    for (size_t i = 0; i < 12; ++i)
    {
        const auto& one = data()["images"][i];
        if (one["sha256"].is_null())
        {
            continue;
        }
        const Configuration c = parse_pdm(one["xml"].get<std::string>());
        const Compiled compiled = compile(c);
        const std::string file = write_pdm(c);
        const Stored stored = store(compiled, file, layout::kConfigLimit - compiled.image.size());
        CHECK(compiled.image.size() + stored.block.size() <= layout::kConfigLimit);
        CHECK_EQ(stored_pdm_file(stored.block), stored.complete ? file : "");
        complete += stored.complete ? 1 : 0;

        std::vector<uint8_t> flash = compiled.image;
        flash.insert(flash.end(), stored.block.begin(), stored.block.end());
        const SplitImage split = split_image(flash);
        CHECK(std::ranges::equal(split.stored, stored.block));
    }
    CHECK(complete > 0);
}
