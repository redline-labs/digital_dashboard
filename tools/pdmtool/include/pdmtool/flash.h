// Programming a unit, with everything that should happen around it: the checks first, then a backup on disk, then
// somebody's yes, and only then the unit. Nothing is changed before that, and none of it can be skipped but the
// question.
#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "pdm_protocol/link.h"
#include "pdm_protocol/read_session.h"
#include "pdmtool/files.h"

namespace pdmtool {

// Connects to the unit with this serial number, or to the only one there is. Throws naming what is there instead.
void connect_to(pdm_protocol::Link& link, pdm_protocol::ReadSession& session, std::optional<uint16_t> serial);

// Programming changes what a race car does with its outputs, so it is done next to it: a bus somebody else bridges
// over a network is refused.
bool may_flash_over(std::string_view channel_id);

struct FlashPlan {
    Loaded configuration;
    std::optional<uint16_t> serial;
    std::filesystem::path backups;  // gets a directory of its own per backup
};

// Returns where the backup is, or nothing if `confirm` said no. Throws if the unit cannot take the configuration, or
// if programming failed.
std::optional<std::filesystem::path> flash(pdm_protocol::Link& link, const FlashPlan& plan,
                                           const std::function<bool(const std::string& question)>& confirm,
                                           const std::function<void(std::string_view)>& report);

}  // namespace pdmtool
