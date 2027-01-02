// The chip put together: what answers where, and what connects one peripheral
// to another.
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "mcore/assembler.h"
#include "mcore/cache.h"
#include "mcore/mpu.h"
#include "mctest/test.h"
#include "sc560002/soc.h"

using namespace sim;
using namespace sim::sc560002;
namespace encode = sim::mcore::encode;

namespace {

constexpr uint32_t kCode = 0x4000;
constexpr uint32_t kHandler = 0x1FF0;
constexpr uint32_t kOtherTable = 0x6000;

// A flash whose every vector leads to a loop, and its program too.
std::vector<uint8_t> idle_flash() {
    std::vector<uint8_t> flash(0x8000, 0xFF);
    const auto loop = encode::br(0, 0);
    for (const uint32_t table : {0u, kOtherTable}) {
        for (uint32_t vector = 0; vector < 128; vector++) {
            mcore::store_be32(&flash[table + 4 * vector], vector == 0 ? kCode : kHandler);
        }
    }
    mcore::store_be16(&flash[kHandler], loop);
    mcore::store_be16(&flash[kCode], loop);
    return flash;
}

struct Chip {
    explicit Chip(const SocConfig& config = {}, std::vector<uint8_t> data_flash = {})
        : soc(config, {.flash = idle_flash(), .data_flash = std::move(data_flash)}, &faults) {
        soc.reset();
    }

    uint32_t read(uint32_t address, unsigned size = 4) {
        return soc.machine().mem.read(address, size);
    }
    void write(uint32_t address, uint32_t value, unsigned size = 4) {
        soc.machine().mem.write(address, size, value);
    }
    void run_us(double us) {
        mcore::Machine& m = soc.machine();
        m.run_until(m.now() + uint64_t(us * double(m.cfg.tick_hz) / 1e6));
    }
    uint8_t reset_cause() {
        return uint8_t(read(map::kReset + 1, 1));
    }
    bool answers(uint32_t address) {
        uint8_t value = 0;
        return soc.machine().peek(address, value);
    }
    void attach(const std::string& path, const std::string& effect, std::map<std::string, double> args = {},
                const std::string& detail = "") {
        common::FaultRecord record{.path = path, .effect = {}, .activation = {}};
        record.effect.name = effect;
        record.effect.detail = detail;
        record.effect.args = std::move(args);
        faults.attach(std::move(record));
        faults.commit();
    }

    common::FaultList faults;
    Sc560002 soc;
};

// Remembers what it hears.
class Listener final : public common::CanNode {
   public:
    bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t) override {
        ids.push_back(frame.id);
        return true;
    }
    std::vector<uint32_t> ids;
};

}  // namespace

TEST(every_peripheral_answers_at_its_page) {
    Chip chip;
    for (const uint32_t address : {map::kFlash,
                                   map::kTestWords,
                                   map::kRam,
                                   map::kErrorFlagsD5,
                                   map::kMisr,
                                   map::kMiosD8,
                                   map::kMiosF8,
                                   map::kEdgePort,
                                   map::kQspi,
                                   map::kPll,
                                   map::kCan0,
                                   map::kCan1,
                                   map::kPorts,
                                   map::kDataFlash,
                                   map::kErrorInjection,
                                   map::kIntc,
                                   map::kErrorFlagsF5,
                                   map::kFlashController,
                                   map::kReset,
                                   map::kSci,
                                   map::kFlashModule,
                                   mcore::Mpu::kBase,
                                   mcore::CacheController::kBase,
                                   mcore::CoreSpaceTail::kBase}) {
        mctest::check(chip.answers(address), std::to_string(address));
    }
    for (const uint32_t address : {map::kFlashSize, map::kRam + map::kRamSize, 0xD00000u, 0xDA0000u, 0xFF000Cu}) {
        mctest::check(!chip.answers(address), std::to_string(address));
    }
}

TEST(images_fill_the_memories_and_the_rest_is_erased) {
    Chip chip({}, {0x12, 0x34});
    CHECK_EQ(chip.read(0), kCode);
    CHECK_EQ(chip.read(map::kFlashSize - 4), 0xFFFF'FFFFu);
    CHECK_EQ(chip.read(map::kDataFlash), 0x1234'FFFFu);
    CHECK_EQ(chip.soc.machine().cpu.pc, kCode);
}

TEST(an_image_that_does_not_fit_is_refused) {
    const auto refused = [](SocImages images) {
        try {
            const Sc560002 soc({}, std::move(images));
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    CHECK(!refused({.flash = std::vector<uint8_t>(map::kFlashSize)}));
    CHECK(refused({.flash = std::vector<uint8_t>(map::kFlashSize + 1)}));
    CHECK(refused({.data_flash = std::vector<uint8_t>(map::kPage + 1)}));
}

TEST(a_reset_starts_from_the_table_and_the_clock_that_were_configured) {
    Chip chip({.reset_vbr = kOtherTable, .syncr_after_reset = 0x0410'843A});
    CHECK_EQ(chip.soc.machine().cpu.cr[mcore::control::kVbr], kOtherTable);
    CHECK_EQ(chip.soc.machine().core_hz(), 24'000'000u);
    CHECK_EQ(Chip().soc.machine().core_hz(), 12'000'000u);
}

TEST(all_sources_are_apart) {
    std::set<int> sources{Sci::kSource};
    size_t count = 1;
    for (const CanModule& module : kCanModules) {
        for (const int source :
             {module.sources.buffers, module.sources.error, module.sources.bus_off, module.sources.wake}) {
            sources.insert(source);
            count++;
        }
    }
    for (unsigned pin = 0; pin < EdgePort::kPins; pin++) {
        sources.insert(EdgePort::kFirstSource + int(pin));
        count++;
    }
    Chip chip;
    for (int source = 0; source < 64; source++) {
        for (Mios* const timers : {chip.soc.mios_d8.get(), chip.soc.mios_f8.get()}) {
            if (timers->irq_line(source) != nullptr) {
                sources.insert(source);
                count++;
            }
        }
    }
    CHECK_EQ(sources.size(), count);
}

TEST(a_provoked_error_drives_the_error_line_until_its_flag_is_cleared) {
    Chip chip;
    std::vector<bool> levels;
    chip.soc.error_line().listen([&levels](bool level, uint64_t) { levels.push_back(level); });
    chip.write(map::kErrorFlagsF5 + 0x104, 1);
    chip.write(map::kErrorFlagsF5 + 0x104, chip.read(map::kErrorInjection + 0x0C));
    CHECK(chip.soc.error_line().level());
    chip.write(map::kErrorFlagsD5, 7);
    CHECK(levels == std::vector<bool>({true, false}));
}

TEST(a_test_word_sets_the_flash_controllers_error_flag) {
    Chip chip;
    constexpr uint32_t kEer = 1u << 15;
    CHECK_EQ(chip.read(map::kFlashController) & kEer, 0u);
    chip.read(map::kTestWords);
    CHECK_EQ(chip.read(map::kFlashController) & kEer, kEer);
    CHECK(!chip.soc.error_line().level());  // uncached: module F5 alone
}

TEST(the_state_of_the_flashs_code_comes_back) {
    Chip chip;
    const Sc560002::FlashEcc changed{.factory_words = false, .stale_checks = {{0x100, 0x5A}}};
    chip.soc.set_flash_ecc(changed);
    CHECK(chip.soc.flash_ecc().factory_words == changed.factory_words);
    CHECK(chip.soc.flash_ecc().stale_checks == changed.stale_checks);
    CHECK_EQ(chip.read(map::kTestWords),
             chip.read(map::kTestWords + 0x20));  // the array's bytes: erased
}

TEST(a_lost_lock_resets_the_chip_with_its_cause) {
    Chip chip({.syncr_after_reset = 0x0410'843A | Pll::kSyncrLolre});
    chip.run_us(1000);
    chip.soc.pll->set_fault(Pll::Fault::Unlock);
    chip.run_us(1000);
    CHECK_EQ(chip.reset_cause(), ResetController::kLol);
}

TEST(a_software_reset_lasts_longer_when_the_clock_has_to_relock) {
    const auto ticks_held = [](uint32_t syncr) {
        Chip chip;
        if (syncr != 0) {
            chip.write(map::kPll, syncr);
        }
        chip.run_us(1000);
        return chip.soc.reset_block->soft_reset_hold();
    };
    CHECK_EQ(ticks_held(0), uint64_t(ResetController::kSoftResetSequenceUs * 240));
    CHECK(ticks_held(0x0410'843A) > ticks_held(0) + 100 * 240);

    Chip chip;
    chip.write(map::kReset, 0x80, 1);
    chip.run_us(100);
    CHECK(!chip.soc.machine().powered);
    chip.run_us(100);
    CHECK(chip.soc.machine().powered);
    CHECK_EQ(chip.reset_cause(), ResetController::kSoft);
}

TEST(each_can_module_is_on_a_bus_of_its_own) {
    Chip chip;
    std::array<Listener, 2> listeners;
    for (size_t n = 0; n < 2; n++) {
        chip.soc.can_bus[n].attach(listeners[n]);
        Listener sender;
        common::CanFrame frame;
        frame.id = uint32_t(0x100 + n);
        chip.soc.can_bus[n].attach(sender);
        chip.soc.can_bus[n].send(sender, frame, 0);
    }
    CHECK(listeners[0].ids == std::vector<uint32_t>{0x100});
    CHECK(listeners[1].ids == std::vector<uint32_t>{0x101});
    CHECK_EQ(chip.soc.can[0]->controller().name(), std::string("can0"));
}

TEST(a_bus_error_takes_the_accesses_that_it_names) {
    Chip chip;
    chip.attach("soc.bus", "read", {{"addr", map::kRam + 0x10}, {"size", 4}});
    chip.write(map::kRam + 0x10, 7);
    CHECK_EQ(chip.soc.machine().mem.read(map::kRam + 0x14, 4), 0u);

    std::vector<uint8_t> flash = idle_flash();
    const uint16_t load = encode::ld(3, 2, 0);
    mcore::store_be16(&flash[kCode], load);
    mcore::store_be16(&flash[kCode + 2], load);
    mcore::store_be16(&flash[kCode + 4], encode::br(0, 0));
    common::FaultList faults;
    Sc560002 soc({}, {.flash = flash}, &faults);
    common::FaultRecord record{.path = "soc.bus", .effect = {}, .activation = {}};
    record.effect.name = "any";
    record.effect.args = {{"addr", map::kRam + 0x10}};
    faults.attach(record);
    faults.commit();
    soc.reset();
    soc.machine().cpu.r[2] = map::kRam + 0x10;
    soc.machine().run_until(10'000);
    CHECK_EQ(soc.machine().records().bus_error_count, 1u);
}

TEST(faults_of_the_k_line_reach_it) {
    Chip chip;
    chip.attach("soc.kline", "low");
    chip.attach("soc.kline", "rx_open", {{"nth", 3}, {"delay_ms", 1}, {"ms", 2}}, "tester");
    const auto& faults = chip.soc.k_line()->faults();
    CHECK(faults.size() >= 2);
    CHECK(faults.front().kind == common::LineFaultKind::ShortToGround);
    CHECK_EQ(faults.front().t1, kNever);
    CHECK(faults.back().kind == common::LineFaultKind::ReceiveOpen);
    CHECK(faults.back().anchored);
}

// A bus error that has taken its one access stays used up, and the K-line keeps one fault, when another point gets one.
TEST(a_later_fault_does_not_repeat_the_earlier_ones) {
    std::vector<uint8_t> flash = idle_flash();
    mcore::store_be16(&flash[kCode], encode::ld(3, 2, 0));
    mcore::store_be16(&flash[kCode + 2], encode::br(0, 0));
    common::FaultList faults;
    Sc560002 soc({}, {.flash = flash}, &faults);
    const auto inject = [&faults](common::FaultRecord record, const char* effect) {
        record.effect.name = effect;
        faults.attach(std::move(record));
        faults.commit();
    };
    common::FaultRecord once{.path = "soc.bus", .effect = {}, .activation = {}};
    once.effect.args = {{"addr", map::kRam + 0x10}};
    once.activation.count = 1;
    inject(once, "any");
    inject({.path = "soc.kline", .effect = {}, .activation = {}}, "low");
    const auto load = [&soc] {
        soc.reset();
        soc.machine().cpu.r[2] = map::kRam + 0x10;
        soc.machine().run_until(soc.machine().now() + 10'000);
    };
    load();
    CHECK_EQ(soc.machine().records().bus_error_count, 1u);
    inject({.path = "soc.can[0].wire", .effect = {}, .activation = {}}, "recessive");
    load();
    CHECK_EQ(soc.machine().records().bus_error_count, 1u);
    CHECK_EQ(soc.k_line()->faults().size(), 1u);
}

TEST(the_fault_points_have_these_paths) {
    Chip chip;
    std::set<std::string> paths;
    for (const common::FaultPointBase* point : chip.faults.points()) {
        paths.insert(point->path());
    }
    for (const char* path : {"soc.kline", "soc.bus", "soc.ram", "soc.ecc.defect", "soc.pll.lock", "soc.reset.pulse",
                             "soc.can[0].wire", "soc.can[0].controller", "soc.can[1].wire", "soc.can[1].controller"}) {
        mctest::check(paths.contains(path), path);
    }
}

TEST(a_restored_snapshot_goes_on_as_the_run_did) {
    Chip chip;
    chip.write(map::kPll, 0x0410'843A);
    chip.write(map::kErrorFlagsF5 + 0x104, 1);
    chip.run_us(100);
    const auto taken = chip.soc.machine().snapshot();
    const auto run_on = [&chip] {
        chip.run_us(500);
        return std::pair(chip.read(map::kPll + 4), chip.soc.machine().core_cycles());
    };
    const auto first = run_on();
    chip.write(map::kReset, 0x80, 1);
    chip.run_us(500);
    chip.soc.machine().restore(taken);
    CHECK(run_on() == first);
}
