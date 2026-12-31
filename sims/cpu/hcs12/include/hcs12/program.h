// A CPU12 program for the decompiler: what an image has. The rest of memory is known only when it runs.
//
// Addresses are the CPU's 16 bits, so of a banked program it has the one page that the image shows. A CALL to another one
// is not described, and neither is a call that pushes something else than its function takes off again.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "decompile/decompiler.h"
#include "hcs12/routines.h"

namespace sim::hcs12 {

// The addresses at which the CPU sees the page that PPAGE has, and which page the image has there.
struct PageWindow {
    uint16_t first;
    uint16_t last;
    uint8_t page;
};

class Program final : public decompile::Program {
   public:
    // `image` as the CPU sees it from `base` on. Throws std::invalid_argument if that goes past $FFFF.
    // Without a `window` no CALL is described.
    Program(const decompile::Language& language, uint16_t base, std::span<const uint8_t> image,
            std::optional<PageWindow> window = {});

    const decompile::Language& language() const override {
        return language_;
    }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    size_t convention_of(uint32_t function) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    static constexpr uint32_t kSize = 0x10000;

    bool is_known(uint32_t address, uint32_t size) const;
    // Nothing where the image has not all of it.
    std::optional<Insn> insn_at(uint32_t address) const;
    // What a call of the function there is, if it is the compiler's.
    struct Known {
        const Routine* routine = nullptr;
        bool switches = false;
    };
    const Known& known_at(uint16_t function);
    // An instruction by itself, whatever the function that it calls is like.
    Instruction described(uint32_t address);
    // Whether the image has what a CALL goes to.
    bool shows(const Insn& call) const;
    enum class Leaves : uint8_t { Unknown, ByRts, ByRtc };
    Leaves leaves(uint16_t function);
    bool has_call_to(uint16_t function) const;

    const decompile::Language& language_;
    std::array<uint8_t, kSize> bytes_{};
    std::bitset<kSize> known_;
    std::map<uint16_t, Known> routines_;
    std::map<uint16_t, size_t> conventions_;
    std::optional<PageWindow> window_;
};

// Where the vectors from `first` to $FFFE go, each once: the functions that the hardware calls.
std::vector<uint32_t> vector_targets(const Program& program, uint16_t first);

}  // namespace sim::hcs12
