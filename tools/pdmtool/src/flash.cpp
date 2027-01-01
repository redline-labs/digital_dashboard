#include "pdmtool/flash.h"

#include <chrono>

#include <spdlog/fmt/chrono.h>
#include <spdlog/fmt/fmt.h>

#include "pdm_protocol/programmer.h"
#include "pdmtool/dump.h"

namespace pdmtool {

using namespace std::chrono_literals;
using pdm_protocol::ProtocolError;

void connect_to(pdm_protocol::Link& link, pdm_protocol::ReadSession& session, std::optional<uint16_t> serial) {
    const auto found = pdm_protocol::discover(link, 2500ms, serial);
    if (serial) {
        for (const auto& beacon : found) {
            if (beacon.serial == *serial) {
                return session.connect(*serial, beacon.nodes);
            }
        }
        return session.connect(*serial);
    }
    if (found.empty()) {
        throw ProtocolError("no PDM found: check its power, the wiring and the bit rate");
    }
    if (found.size() > 1) {
        std::string serials;
        for (const auto& beacon : found) {
            serials += fmt::format("{}{}", serials.empty() ? "" : ", ", beacon.serial);
        }
        throw ProtocolError("found PDMs " + serials + ": choose one with --serial");
    }
    session.connect(found.front().serial, found.front().nodes);
}

bool may_flash_over(std::string_view channel_id) {
    return !channel_id.starts_with("zenoh:");
}

std::optional<std::filesystem::path> flash(pdm_protocol::Link& link, const FlashPlan& plan,
                                           const std::function<bool(const std::string& question)>& confirm,
                                           const std::function<void(std::string_view)>& report) {
    const Loaded& next = plan.configuration;
    if (!next.type) {
        throw std::runtime_error("the image does not say which model it is for: give --type");
    }
    pdm_protocol::ReadSession session(link);
    connect_to(link, session, plan.serial);
    const auto unit = pdm_protocol::check_unit(session, *next.type, next.data);
    report(fmt::format("{} with serial number {}, {}", pdm_config::to_string(*next.type), unit.serial, unit.firmware));

    report("Backing up what is in it");
    const auto backup = pdm_protocol::Backup::read(session);
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const std::filesystem::path directory = plan.backups / std::to_string(unit.serial) / fmt::format("{:%Y%m%d-%H%M%S}", now);
    write_dump(session, unit, backup.image(), pdm_protocol::Backup::ranges(), 0, directory);
    report("Saved in " + directory.string());

    if (!confirm(fmt::format("All outputs of PDM {} switch off while it is programmed. Continue?", unit.serial))) {
        return std::nullopt;
    }
    try {
        pdm_protocol::Programmer(session).program(*next.type, next.data, backup, report);
    } catch (const std::exception& e) {
        throw ProtocolError(fmt::format("{}\nIts outputs may be off until it is programmed again. What was in it is in {}",
                                        e.what(), directory.string()));
    }
    session.disconnect();
    return directory;
}

}  // namespace pdmtool
