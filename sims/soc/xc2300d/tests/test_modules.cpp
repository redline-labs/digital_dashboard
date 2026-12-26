// The modules register by register: port levels, the serial channels, GPT1, the ADC's scan, CCU6's duty, the resets, and
// registers nobody has.
#include <array>
#include <cmath>
#include <vector>

#include "bench.h"

using namespace sim;
using namespace sim::xc2300d;

TEST(ports_inputs_and_outputs) {
    Bench b;
    b.soc.ports->set_input(Port::P2, 0x0003, 0x0001);
    CHECK_EQ(b.r(0xFF84) & 3, 1);
    b.w(0xE842, 0x0080);  // P2.1 a push-pull output
    CHECK_EQ(b.soc.ports->driven(Port::P2), 0x0002);
    b.w(0xFFA6, 0x0002);
    CHECK_EQ(b.r(0xFF84) & 3, 3);
    b.w(0xE9C8, 0x0002 << 0);          // P2_OMRL: set bit 1 (again)
    b.w(0xE9C8, 0x0002 << 8);          // and clear it
    CHECK_EQ(b.r(0xFFA6) & 2, 0);
    b.soc.ports->set_input(Port::P2, 0x0002, 0x0002);
    CHECK_EQ(b.r(0xFF84) & 2, 0);      // an output keeps its level
    b.w(0xE85A, 0x00A0);               // P2.13 has a register too
    CHECK_EQ(b.r(0xE85A), 0x00A0);
}

TEST(a_serial_channel_sends_and_receives) {
    Bench b;
    std::vector<std::pair<uint16_t, uint64_t>> sent;
    b.soc.usic[0]->on_word = [&](uint16_t word, uint64_t now) { sent.emplace_back(word, now); };
    const uint32_t u = kUsic0Base;
    b.w(u + 0x04, 0x8000 | 590);     // fractional divider 590/1024
    b.w(u + 0x1C, 0x3C00);           // 16 time quanta
    b.w(u + 0x1E, 19);               // over 20
    b.w(u + 0x32, 0x0707);           // eight bits
    b.w(u + 0x3C, 0x0500);           // TDEN, TDSSM
    b.w(u + 0x10, 0x0002);           // ASC
    CHECK(std::abs(b.soc.usic[0]->bit_rate() - 115'200) < 200);
    const uint64_t from = b.now();
    b.w(u + 0x80, 0x0155);
    b.run(100'000);
    CHECK_EQ(sent.size(), 1u);
    CHECK_EQ(sent.at(0).first, 0x55);
    CHECK(std::abs(double(sent[0].second - from) - 10 * 64e6 / 115'200) < 100);

    b.soc.usic[0]->feed(0x41);
    b.soc.usic[0]->feed(0x42);
    b.soc.usic[0]->feed(0x43);
    b.run(100'000);
    CHECK_EQ(b.r(u + 0x5C), 0x41);
    CHECK_EQ(b.r(u + 0x5C), 0x43);  // there are two buffers: the second byte was lost
    CHECK((b.r(u + 0x44) & 0x0800) != 0);
    b.w(u + 0x10, 0);
    b.w(u + 0x80, 0x11);
    b.run(100'000);
    CHECK_EQ(sent.size(), 1u);  // off: nothing is sent
}

TEST(gpt_counts_and_requests_at_its_end) {
    Bench b;
    b.w(0xFF42, 0x0040 | 0x0080);  // T3 running down, fGPT / 8
    b.w(0xFE42, 100);
    b.run(80);
    CHECK_EQ(b.r(0xFE42), 90);
    CHECK((b.r(0xFF62) & 0x80) == 0);
    b.run(8 * 100);
    CHECK((b.r(0xFF62) & 0x80) != 0);
    CHECK(b.r(0xFE42) > 0xFF00);
}

TEST(the_adc_scans_from_the_highest_channel) {
    Bench b;
    b.soc.adc->set_input(0, 0x123);
    b.soc.adc->set_input(4, 5000);
    CHECK_EQ(b.soc.adc->input(4), 0xFFF);
    b.w(kAdcBase + 0x10, 0x03FF);      // on
    b.w(kAdcBase + 0x18, 2);           // the scan's slot
    b.w(kAdcBase + 0xC0, 0x0100);      // twelve bits
    b.w(kAdcBase + 0x20 + 8, 0x1000);  // channel 4 to result 1
    b.w(kAdcBase + 0xE8, 0x0011);
    b.w(kAdcBase + 0xEC, 0x0201);      // gate open, load
    CHECK_EQ(b.r(kAdcBase + 0x12) >> 3 & 0x1F, 4);
    b.run(10'000);
    CHECK_EQ(b.soc.adc->conversions(), 2u);
    CHECK_EQ(b.r(kAdcBase + 0x80), 3);
    CHECK_EQ(b.r(kAdcBase + 0x40), 0x0123);
    CHECK_EQ(b.r(kAdcBase + 0x42), 0x4FFF);
    CHECK_EQ(b.r(kAdcBase + 0x80), 0);  // read: no longer valid
}

TEST(ccu6_duty_comes_from_the_shadows) {
    Bench b;
    const uint32_t c = kCcu60Base;
    b.w(c + 0x46, 0x0001);  // channel 0 compares
    b.w(c + 0x12, 999);
    b.w(c + 0x20, 250);
    b.w(c + 0x26, 0x0042);  // take the shadows, run
    b.run(100);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.75) < 1e-9);
    CHECK(std::abs(b.soc.ccu60->frequency() - 64'000) < 1e-6);
    b.w(c + 0x20, 500);
    b.run(5000);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.75) < 1e-9);  // no transfer was asked for
    b.w(c + 0x26, 0x0040);
    b.run(5000);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.5) < 1e-9);
}

TEST(a_register_nobody_has_reads_and_writes_without_harm) {
    Bench b;
    int calls = 0;
    b.soc.m.on_unmodelled = [&](uint32_t, bool, uint16_t) { calls++; };
    for (const uint32_t address : {0xEFF0u, 0x20'3FF0u, 0xF1F0u}) {
        b.w(address, 0x1234);
        b.r(address);
    }
    CHECK(calls > 0);
    b.run(1000);
    CHECK_EQ(b.soc.m.reset_count(), 1u);
}

TEST(a_snapshot_keeps_the_timers_where_they_were) {
    Bench b;
    const uint32_t c = kCcu60Base;
    b.w(0xFF42, 0x0040 | 0x0080);  // T3 down, fGPT / 8
    b.w(0xFE42, 100);
    b.w(0xF054, 0xFF00);           // CAPCOM2's T7 from 0xFF00
    b.w(0xFF20, 0x0041);
    b.w(c + 0x46, 0x0001);         // CCU60: channel 0, 25 %
    b.w(c + 0x12, 999);
    b.w(c + 0x20, 250);
    b.w(c + 0x26, 0x0042);
    b.run(123);
    b.w(c + 0x20, 500);            // a shadow that waits for its transfer
    const auto values = [&] {
        return std::array{unsigned{b.r(0xFE42)}, unsigned{b.r(0xF050)}, unsigned{b.r(0xFF62)}, unsigned{b.r(c + 0x10)}};
    };

    const auto snapshot = b.soc.m.snapshot();
    const auto then = values();
    b.run(4321);  // no whole number of periods
    const auto later = values();
    CHECK(later[0] != then[0] && later[1] != then[1] && later[3] != then[3]);
    b.w(c + 0x26, 0x0040);
    b.run(5000);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.5) < 1e-9);
    b.w(0xF050, 5);
    b.w(0xFE42, 5);

    b.soc.m.restore(snapshot);
    CHECK(values() == then);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.75) < 1e-9);
    b.run(4321);
    CHECK(values() == later);
    b.w(c + 0x26, 0x0040);
    b.run(5000);
    CHECK(std::abs(b.soc.ccu60->duty(0) - 0.5) < 1e-9);
}

TEST(a_snapshot_keeps_a_security_command_half_given) {
    constexpr uint32_t kCommand = 0xF0C0, kStatus = 0xF0C2;
    Bench b;
    const uint16_t before = b.r(kStatus);
    b.w(kCommand, 0xAAAA);
    b.w(kCommand, 0x5554);
    const auto snapshot = b.soc.m.snapshot();
    const auto finish = [&] {
        b.w(kCommand, 0x9600u | uint8_t(~before));
        b.w(kCommand, 0x0855);
        return b.r(kStatus);
    };
    b.w(kCommand, 0);  // no command: from the start again
    CHECK_EQ(finish(), before);
    b.soc.m.restore(snapshot);
    CHECK_EQ(finish(), 0x0855);
}
