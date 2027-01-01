#include "pdmtool/dump.h"

#include <algorithm>
#include <set>

#include <spdlog/fmt/fmt.h>

#include "crc/crc.h"
#include "pdm_config/error.h"
#include "pdm_config/image.h"
#include "pdm_config/layout.h"
#include "pdm_config/stored_config.h"
#include "pdmtool/files.h"

namespace pdmtool {

namespace layout = pdm_config::layout;

namespace {

bool has_all(const Image& image, uint32_t from, uint32_t to) {
    for (uint32_t a = from; a < to; ++a) {
        if (!image.contains(a)) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> bytes_of(const Image& image, uint32_t from, uint32_t to) {
    std::vector<uint8_t> out;
    for (uint32_t a = from; a < to; ++a) {
        out.push_back(image.at(a));
    }
    return out;
}

std::string record(char type, std::span<const uint8_t> body) {
    uint32_t sum = 0;
    std::string line = fmt::format("S{}", type);
    for (const uint8_t b : body) {
        line += fmt::format("{:02X}", b);
        sum += b;
    }
    return line + fmt::format("{:02X}\n", static_cast<uint8_t>(~sum));
}

// What PDM Manager keeps behind the image, or nothing.
std::vector<uint8_t> stored_behind(const Image& image, uint32_t at) {
    if (!has_all(image, at, at + 4)) {
        return {};
    }
    const auto length = static_cast<uint32_t>(pdm_config::stored_length(bytes_of(image, at, at + 4)));
    if (length == 0 || at + length > layout::kUnlockB || !has_all(image, at, at + length)) {
        return {};
    }
    return bytes_of(image, at, at + length);
}

}  // namespace

std::string to_srec(const Image& image, const std::string& header) {
    std::string out;
    {
        std::vector<uint8_t> body{0, 0, 0};
        body.insert(body.end(), header.begin(), header.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(header.size(), 60)));
        body[0] = static_cast<uint8_t>(body.size());  // count: address, header and checksum, at most 63
        out += record('0', body);
    }
    auto it = image.begin();
    while (it != image.end()) {
        const uint32_t start = it->first;
        std::vector<uint8_t> chunk;
        while (it != image.end() && chunk.size() < 32 && it->first == start + chunk.size()) {
            chunk.push_back(it->second);
            ++it;
        }
        std::vector<uint8_t> body{static_cast<uint8_t>(chunk.size() + 3), static_cast<uint8_t>(start >> 8),
                                  static_cast<uint8_t>(start)};
        body.insert(body.end(), chunk.begin(), chunk.end());
        out += record('1', body);
    }
    out += record('9', std::vector<uint8_t>{3, 0, 0});
    return out;
}

BlockCheck check_block(const Image& image, uint32_t base, uint8_t format) {
    BlockCheck check;
    if (!has_all(image, base, base + 4)) {
        return check;
    }
    check.present = true;
    check.length = (uint32_t{image.at(base + 2)} << 8) | image.at(base + 3);
    check.header_ok = image.at(base) == 0 && image.at(base + 1) == format && check.length >= 6 &&
                      check.length <= 0x8000 - base && has_all(image, base, base + check.length);
    if (!check.header_ok) {
        return check;
    }
    check.bytes = bytes_of(image, base, base + check.length);
    const auto body = std::span<const uint8_t>(check.bytes).first(check.length - 2);
    const uint16_t stored = static_cast<uint16_t>((check.bytes[check.length - 2] << 8) | check.bytes[check.length - 1]);
    check.crc_ok = crc::compute<crc::kCrc16CcittFalse>(body) == stored;
    return check;
}

nlohmann::json write_dump(const pdm_protocol::ReadSession& session, const pdm_protocol::UnitInfo& unit,
                          const Image& image, std::span<const pdm_protocol::Range> ranges, double seconds,
                          const std::filesystem::path& out) {
    std::filesystem::create_directories(out);
    write_text(out / "image.s19", to_srec(image, "pdm serial " + std::to_string(unit.serial)));

    nlohmann::json manifest;
    manifest["serial"] = unit.serial;
    manifest["model"] = unit.type ? nlohmann::json(pdm_config::to_string(*unit.type)) : nlohmann::json(nullptr);
    manifest["hardware_revision"] = unit.revision;
    manifest["firmware"] = unit.firmware;
    manifest["seconds"] = seconds;
    manifest["ranges"] = nlohmann::json::array();
    for (const pdm_protocol::Range& range : ranges) {
        manifest["ranges"].push_back(
            {{"from", fmt::format("${:04X}", range.from)}, {"to", fmt::format("${:04X}", range.to - 1)},
             {"name", std::string(range.name)}});
    }
    std::set<uint32_t> types;
    for (const auto& frame : session.sent()) {
        types.insert(frame.id & 0x0F);
    }
    manifest["requests_sent"] = types;
    manifest["reads_retried"] = session.retries();

    const auto blocks = {std::make_tuple("config", uint32_t{layout::kConfig}, layout::kConfigFormat),
                         std::make_tuple("current_cal", uint32_t{layout::kCurrentCal}, uint8_t{1})};
    for (const auto& [name, base, format] : blocks) {
        BlockCheck check = check_block(image, base, format);
        nlohmann::json entry{{"present", check.present}};
        if (check.present) {
            entry["header_ok"] = check.header_ok;
            entry["length"] = check.length;
        }
        if (check.header_ok) {
            entry["crc_ok"] = check.crc_ok;
            if (base == layout::kConfig) {
                const std::vector<uint8_t> stored = stored_behind(image, base + check.length);
                check.bytes.insert(check.bytes.end(), stored.begin(), stored.end());
                entry["stored"] = stored.size();
                try {
                    const std::string file = pdm_config::stored_pdm_file(stored);
                    if (!file.empty()) {
                        write_text(out / "config.pdm", file);
                    }
                } catch (const pdm_config::ConfigError& e) {
                    entry["stored_error"] = e.what();
                }
            }
            write_bytes(out / (std::string(name) + ".bin"), check.bytes);
        }
        manifest[name] = entry;
    }
    if (has_all(image, layout::kFactory, layout::kFactoryEnd)) {
        write_bytes(out / "factory.bin", bytes_of(image, layout::kFactory, layout::kFactoryEnd));
        manifest["factory"] = {{"present", true}, {"model_byte", image.at(layout::kFactoryModel)}};
    }
    if (has_all(image, 0xCF6B, 0xFE00)) {
        write_bytes(out / "bootloader.bin", bytes_of(image, 0xCF6B, 0xFE00));
    }
    write_text(out / "manifest.json", manifest.dump(2) + "\n");
    return manifest;
}

}  // namespace pdmtool
