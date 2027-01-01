// The file a unit's flash comes from: a flash programming file (.0pa), an ELF, or a raw image read off a unit.
//
// A .0pa is Intel hex with header lines ('$' and ';') and a record type of its own, 0x10: data that ends a block. Its
// addresses are not the core's: the flash is 0x8000 further up, and what is below 0x8000 (a routine that the programmer
// runs from RAM) is not programmed. The EEPROM's defaults come with the data flash, at 0xDF8000. The page at 0xFF0000
// is registers: a boot loader accepts its bytes and discards them, and so does this.
//
// An ELF's sections are taken at their load addresses, which are the file addresses of a .0pa. A raw image is all of
// the flash from the core's address 0, boot loader included, without the data flash.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "sc560002/soc.h"

namespace sim::mk60e5 {

// The core's address 0 in the file.
inline constexpr uint32_t kFlashFileOffset = 0x8000;

// Whether the file starts with an ELF's magic number. Throws std::runtime_error if it cannot be read.
bool is_elf_file(const std::filesystem::path& path);

// The flash and the data flash as the file programs them, erased (0xFF) where it has no data. Throws
// std::runtime_error, naming the file and the line or the address, on a file that is damaged, that gives one address
// two values, or that has data where the unit has no memory for it.
sc560002::SocImages read_flash_file(const std::filesystem::path& path);
// The same of a .0pa's text. `name` is for messages.
sc560002::SocImages parse_flash_text(std::string_view text, const std::string& name);
// The same of an ELF's bytes.
sc560002::SocImages parse_flash_elf(std::string_view bytes, const std::string& name);

}  // namespace sim::mk60e5
