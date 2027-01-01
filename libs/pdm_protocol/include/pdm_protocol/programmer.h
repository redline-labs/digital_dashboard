// SPDX-License-Identifier: GPL-3.0-or-later
//
// Replaces a unit's configuration, the way PDM Manager does. The only code in
// the tree that can change a PDM.
//
// A wrong step here costs more than a configuration: the unit accepts an erase
// that runs on into its password record and its own current calibration, which
// nobody can make again. So the erased range is a constant and not an argument,
// and programming takes a Backup, which only comes from having read one.
#ifndef PDM_PROTOCOL_PROGRAMMER_H
#define PDM_PROTOCOL_PROGRAMMER_H

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "pdm_config/model.h"
#include "pdm_protocol/read_session.h"

namespace pdm_protocol
{

// What a unit cannot get back from anywhere else: its factory data, its
// configuration region whatever is in it, its password record and calibration.
class Backup
{
public:
    static Backup read(ReadSession& session, const std::function<void(const Range&)>& progress = {});
    static std::span<const Range> ranges();

    const UnitInfo& unit() const { return unit_; }
    const Image& image() const { return image_; }

private:
    Backup() = default;
    UnitInfo unit_;
    Image image_;
};

// The unit can take this data: the model it is for, the firmware version, no
// password. Throws if not. `data` is an image and what is stored behind it.
UnitInfo check_unit(ReadSession& session, pdm_config::PdmType type, std::span<const uint8_t> data);

class Programmer
{
public:
    using Report = std::function<void(std::string_view)>;

    explicit Programmer(ReadSession& session) : session_(session) { }

    // Checks the unit as check_unit() does, and that the backup is of it. Then
    // halts it, erases, writes, reads back and restarts it. Its outputs are off
    // from the first of these until it has restarted. If this throws after that
    // it stays halted, and can simply be programmed again.
    void program(pdm_config::PdmType type, std::span<const uint8_t> data, const Backup& backup, const Report& report = {});

private:
    void write_block(wire::Region region, uint16_t offset, std::span<const uint8_t> data);
    void control(uint16_t offset, std::span<const uint8_t> key);
    void erase_config();
    void program_block(uint16_t offset, std::span<const uint8_t> data);
    void restart();

    ReadSession& session_;
};

} // namespace pdm_protocol

#endif // PDM_PROTOCOL_PROGRAMMER_H
