// The whole unit with a program that does nothing: a test reaches its chips as a program would, by the registers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

#include "mcore/assembler.h"
#include "mctest/test.h"
#include "mk60e5/board/ecu.h"
#include "sc560002/map.h"

namespace sim::mk60e5::test {

namespace map = sc560002::map;

// A flash with a loop, and a vector table that leads to it.
inline sc560002::SocImages idle_images(uint32_t table = Ecu::kApplication) {
    constexpr uint32_t kVectors = 128;
    const uint32_t loop = table + 4 * kVectors;
    std::vector<uint8_t> flash(loop + 2, 0xFF);
    for (uint32_t vector = 0; vector < kVectors; vector++) {
        mcore::store_be32(&flash[table + 4 * vector], loop);
    }
    mcore::store_be16(&flash[loop], mcore::encode::br(0, 0));
    return {.flash = std::move(flash)};
}

struct EcuBench {
    Ecu ecu;

    explicit EcuBench(EcuConfig config = {.images = idle_images()}) : ecu(std::move(config)) {
    }

    uint64_t now() {
        return ecu.machine().now();
    }
    void run_ms(double ms) {
        mcore::Machine& m = ecu.machine();
        m.run_until(m.now() + uint64_t(ms * double(m.cfg.tick_hz) / 1000));
    }
    uint32_t read(uint32_t address, unsigned size) {
        return ecu.machine().mem.read(address, size);
    }
    void write(uint32_t address, unsigned size, uint32_t value) {
        ecu.machine().mem.write(address, size, value);
    }

    // One select of a chip on the queued SPI, to its end. The replies to its frames.
    std::vector<uint32_t> transfer(uint8_t select, unsigned bits, std::initializer_list<uint32_t> words) {
        constexpr uint32_t kTransmit = map::kQspi + 0x400;
        constexpr uint32_t kReceive = map::kQspi + 0x440;
        constexpr uint32_t kCommand = map::kQspi + 0x480;
        constexpr uint32_t kKeepSelect = 0x4000'0000;
        write(map::kQspi, 2, 0xC000);
        uint32_t k = 0;
        for (const uint32_t word : words) {
            const bool last = k + 1 == words.size();
            write(kTransmit + 2 * k, 2, word);
            write(kCommand + 4 * k, 4, (last ? 0 : kKeepSelect) | (bits & 0xF) << 16 | uint8_t(~select));
            k++;
        }
        write(map::kQspi + 0x0C, 2, k - 1);
        write(map::kQspi + 0x08, 2, 0x8200);
        constexpr uint32_t kDone = 0x200;
        for (int poll = 0; poll < 1000 && (read(map::kQspi + 0x10, 2) & kDone) == 0; poll++) {
            run_ms(0.01);
        }
        CHECK((read(map::kQspi + 0x10, 2) & kDone) != 0);
        write(map::kQspi + 0x10, 2, kDone | 0x100);
        std::vector<uint32_t> replies;
        for (uint32_t at = 0; at < k; at++) {
            replies.push_back(read(kReceive + 2 * at, 2));
        }
        return replies;
    }
    void write_asic(uint32_t address, uint32_t value) {
        transfer(spi_select::kAsic, 10, {address | asic_reg::kWriteBit, value});
    }

    uint32_t pins(sc560002::Port port) {
        return read(map::kPorts + 0x18 + uint32_t(port), 1);
    }
    // The pins of port D that the program drives.
    void drive_port_d(uint8_t outputs, uint8_t levels) {
        write(map::kPorts + 0x03, 1, levels);
        write(map::kPorts + 0x0F, 1, outputs);
    }
    void relay_command(uint8_t command) {
        for (int bit = 0; bit < 4; bit++) {
            const uint8_t data = (command >> bit & 1) != 0 ? port_pin::kRelayData : uint8_t{0};
            drive_port_d(port_pin::kRelayData | port_pin::kRelayClock, data);
            drive_port_d(port_pin::kRelayData | port_pin::kRelayClock, data | port_pin::kRelayClock);
        }
    }
};

}  // namespace sim::mk60e5::test
