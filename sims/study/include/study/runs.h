// What the firmware was seen to do in the simulator: recordings (common/profile.h), each kept under the name of what was
// done with the box meanwhile, in a directory beside the annotations. They can be made again, so they are files to add
// and delete, without a history.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "annotations/store.h"
#include "common/profile.h"
#include "decompile/decompiler.h"

namespace sim::study {

class Runs {
   public:
    // STORE.runs, beside the store's file
    Runs(const std::filesystem::path& store, annotations::Firmware firmware);

    // Reads what is there, if that changed. True if it did.
    bool refresh();
    // Takes a copy. One of that name is replaced; true if there was one. Throws std::runtime_error if it is not a profile
    // of this firmware.
    bool add(const std::string& name, const std::filesystem::path& file);
    void remove(const std::string& name);

    const std::vector<std::string>& names() const { return names_; }
    bool empty() const { return names_.empty(); }

    // ---- all of them together
    struct Instruction {
        uint64_t count = 0;
        bool conditional = false;
        uint64_t taken = 0;
        std::vector<bool> runs;  // which of names() it ran in
    };
    const Instruction* instruction(uint32_t at) const;
    const std::map<uint32_t, Instruction>& instructions() const { return instructions_; }

    using Way = common::Profile::Way;
    struct Branch {
        Way way{};
        uint32_t from = 0;
        uint32_t to = 0;
        uint64_t count = 0;
    };
    const std::vector<Branch>& branches() const { return branches_; }

    // Reads and writes, and how often
    const std::map<decompile::Reference, uint64_t>& accesses() const { return accesses_; }
    // What the hardware moved, by where to and where from
    const std::map<std::pair<uint32_t, uint32_t>, uint64_t>& moves() const { return moves_; }

   private:
    using Files = std::map<std::string, std::pair<std::filesystem::file_time_type, uintmax_t>>;
    std::filesystem::path file_of(const std::string& name) const;
    common::Profile read(const std::filesystem::path& file) const;

    const std::filesystem::path directory_;
    const annotations::Firmware firmware_;
    Files files_;
    std::vector<std::string> names_;
    std::map<uint32_t, Instruction> instructions_;
    std::vector<Branch> branches_;
    std::map<decompile::Reference, uint64_t> accesses_;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> moves_;
};

}  // namespace sim::study
