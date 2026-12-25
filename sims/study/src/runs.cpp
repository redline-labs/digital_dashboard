#include "study/runs.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <tuple>

#include <spdlog/spdlog.h>

namespace sim::study {

namespace {
constexpr const char* kExtension = ".profile";
}

Runs::Runs(const std::filesystem::path& store, annotations::Firmware firmware)
    : directory_(std::filesystem::path(store).replace_extension(".runs")), firmware_(std::move(firmware)) {
}

std::filesystem::path Runs::file_of(const std::string& name) const {
    const auto fits = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_';
    };
    if (name.empty() || name.size() > 100 || !std::ranges::all_of(name, fits)) {
        throw std::runtime_error("a run's name is up to 100 letters, digits, spaces, - and _, not \"" + name + "\"");
    }
    return directory_ / (name + kExtension);
}

common::Profile Runs::read(const std::filesystem::path& file) const {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read " + file.string());
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    common::Profile profile;
    try {
        profile = common::profile_from_text(text);
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(file.string() + ": " + e.what());
    }
    if (profile.board != firmware_.board || profile.firmware != firmware_.hash) {
        throw std::runtime_error(file.string() + " is of another firmware: " + profile.board + " " + profile.firmware);
    }
    return profile;
}

bool Runs::add(const std::string& name, const std::filesystem::path& file) {
    const std::filesystem::path to = file_of(name);
    const std::string text = common::to_text(read(file));
    std::filesystem::create_directories(directory_);
    const bool replaces = std::filesystem::exists(to);
    // In one step, for others that read it: written elsewhere, then renamed.
    std::filesystem::path partial = to;
    partial += ".partial";
    std::ofstream out(partial, std::ios::binary);
    out << text;
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + partial.string());
    }
    std::filesystem::rename(partial, to);
    files_.clear();  // read it again, however little its size and time differ
    return replaces;
}

void Runs::remove(const std::string& name) {
    if (!std::filesystem::remove(file_of(name))) {
        throw std::runtime_error("there is no run \"" + name + "\"");
    }
}

bool Runs::refresh() {
    Files files;
    std::error_code error;  // (there may be no directory yet)
    for (const auto& entry : std::filesystem::directory_iterator(directory_, error)) {
        if (entry.path().extension() == kExtension) {
            std::error_code gone;
            const auto time = entry.last_write_time(gone);
            const auto size = entry.file_size(gone);
            if (!gone) {
                files[entry.path().stem().string()] = {time, size};
            }
        }
    }
    if (files == files_) {
        return false;
    }
    files_ = std::move(files);
    names_.clear();
    instructions_.clear();
    branches_.clear();
    accesses_.clear();
    moves_.clear();

    std::vector<common::Profile> profiles;
    for (const auto& entry : files_) {
        try {
            profiles.push_back(read(directory_ / (entry.first + kExtension)));
            names_.push_back(entry.first);
        } catch (const std::runtime_error& e) {
            SPDLOG_WARN("left out: {}", e.what());
        }
    }
    std::map<std::tuple<uint32_t, uint32_t, Way>, uint64_t> branches;
    for (size_t k = 0; k < profiles.size(); k++) {
        for (const auto& i : profiles[k].instructions) {
            Instruction& all = instructions_[i.at];
            all.runs.resize(profiles.size());
            all.runs[k] = true;
            all.count += i.count;
            all.conditional = all.conditional || i.conditional;
            all.taken += i.taken;
        }
        for (const auto& b : profiles[k].branches) {
            branches[{b.from, b.to, b.way}] += b.count;
        }
        for (const auto& a : profiles[k].accesses) {
            using Kind = decompile::Reference::Kind;
            accesses_[{a.write ? Kind::Write : Kind::Read, a.from, a.to}] += a.count;
        }
        for (const auto& m : profiles[k].moves) {
            moves_[{m.to, m.from}] += m.count;
        }
    }
    for (const auto& [key, count] : branches) {
        branches_.push_back({std::get<2>(key), std::get<0>(key), std::get<1>(key), count});
    }
    return true;
}

const Runs::Instruction* Runs::instruction(uint32_t at) const {
    const auto it = instructions_.find(at);
    return it != instructions_.end() ? &it->second : nullptr;
}

}  // namespace sim::study
