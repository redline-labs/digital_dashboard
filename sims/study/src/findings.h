// What a study found, in a file for the next time, where it took long. It can always be found again: one that is
// damaged, or of another firmware or another build of the simulator, is as if there were none.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "study/analysis.h"

namespace sim::study {

struct Findings {
    std::vector<annotations::Annotation> annotations;  // that they were found with
    std::set<uint32_t> functions;
    std::set<uint32_t> called;
    std::map<uint32_t, Analysis> analyses;
    bool operator==(const Findings&) const = default;
};

// `made_by`: all else that they depend on. Written elsewhere and then renamed, for others that read it.
void write_findings(const std::filesystem::path& file, const std::string& made_by, const Findings& findings);
std::optional<Findings> read_findings(const std::filesystem::path& file, const std::string& made_by);

}  // namespace sim::study
