// grayhill_keypad_reconfigure's plans applied to a keypad running its own firmware: the shipped example, which has to
// survive a power cycle and leave the serial number alone, and a move to another node ID. Skips without
// --flash and --eeprom; the comparison with a keypad that was set up by other means also needs
// --eeprom-configured, that keypad's EEPROM.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "canopen/bus.h"
#include "canopen/eds_parser.h"
#include "canopen/sdo.h"
#include "common/files.h"
#include "grayhill3k/top/served.h"
#include "images.h"
#include "mctest/test.h"
#include "reconfigure_apply.h"
#include "reconfigure_config.h"
#include "reconfigure_plan.h"

using namespace sim;
using common::CanFrame;

namespace {

using grayhill3k::test::kEeprom;
using grayhill3k::test::kFlash;
const mctest::Option kConfigured{"eeprom-configured", "the EEPROM of a keypad set up as the shipped example says"};

// False, and the test is marked skipped, if one of the images is not there.
bool have_images(std::initializer_list<const mctest::Option*> images) {
    for (const mctest::Option* const image : images) {
        if (image->value().empty()) {
            mctest::skip(("no --" + image->name()).c_str());
            return false;
        }
    }
    return true;
}

// The tool's bus, with a simulated keypad on it. Time is the keypad's: it runs while the tool waits.
class KeypadBus final : public canopen::Bus, private common::CanNode {
   public:
    explicit KeypadBus(const std::string& eeprom) {
        grayhill3k::KeypadOptions options;
        options.flash = kFlash.value();
        options.eeprom = eeprom;
        keypad_ = grayhill3k::make_keypad(options);
        keypad_->can_bus.attach(*this);
        poll(canopen::Duration{200});  // it boots
    }

    void send(const CanFrame& frame) override {
        keypad_->can_bus.send(*this, frame, keypad_->m().now());
    }
    void poll(canopen::Duration budget) override {
        const uint64_t cycles = uint64_t(budget.count()) * (grayhill3k::kClockHz / 1000);
        const avr::Stop stop = keypad_->m().run_until(keypad_->m().now() + cycles);
        CHECK(stop.kind == avr::StopKind::Limit);
        while (!received_.empty()) {
            const CanFrame frame = received_.front();
            received_.pop_front();
            deliver(frame);
        }
    }
    canopen::Clock::time_point now() const override {
        const std::chrono::microseconds elapsed(keypad_->m().now() / (grayhill3k::kClockHz / 1'000'000));
        return canopen::Clock::time_point{} + std::chrono::hours(1) + elapsed;
    }

    std::vector<uint8_t> eeprom() const {
        const auto cells = keypad_->soc.eeprom->contents();
        return {cells.begin(), cells.end()};
    }

   private:
    bool receive(const CanFrame& frame, const common::CanNode&, uint64_t) override {
        received_.push_back(frame);
        return true;
    }

    std::unique_ptr<grayhill3k::Keypad> keypad_;
    std::deque<CanFrame> received_;
};

// Builds the plan for a config and applies it. An exit code of the tool's.
int apply(const std::string& yaml, KeypadBus& bus, bool single_node_bus) {
    const std::vector<uint8_t> eds = common::read_file(GRAYHILL_EDS_PATH);
    const auto parsed = canopen::parse_eds(std::string(eds.begin(), eds.end()));
    CHECK(parsed.ok());

    std::vector<std::string> errors;
    const auto config = grayhill::parse_reconfig_config(yaml, errors);
    const auto plan = config ? grayhill::build_plan(*config, parsed.od, errors) : std::nullopt;
    CHECK(plan.has_value());
    if (!plan) {
        return grayhill::exit_code::kUsageError;
    }
    grayhill::ApplyOptions options;
    options.singleNodeBus = single_node_bus;
    return grayhill::apply_plan(*plan, bus, options);
}

std::string example() {
    const std::vector<uint8_t> text = common::read_file(GRAYHILL_EXAMPLE_CONFIG);
    return {text.begin(), text.end()};
}

uint64_t read_object(KeypadBus& bus, uint8_t node, uint16_t index, uint8_t sub) {
    canopen::SdoClient sdo(bus, node);
    const auto value = sdo.upload(index, sub);
    CHECK(value.has_value());
    return value.has_value() ? value->as_uint() : ~uint64_t{0};
}

// An EEPROM image in a file, for as long as a keypad needs it to power up from.
struct TemporaryImage {
    std::string path = "grayhill3k_test_reconfigure.bin";

    explicit TemporaryImage(const std::vector<uint8_t>& bytes) {
        std::ofstream out(path, std::ios::binary);
        std::copy(bytes.begin(), bytes.end(), std::ostreambuf_iterator<char>(out));
    }
    ~TemporaryImage() {
        std::remove(path.c_str());
    }
    TemporaryImage(const TemporaryImage&) = delete;
    TemporaryImage& operator=(const TemporaryImage&) = delete;
};

constexpr uint8_t kNode = 0x0A;  // the example's `current`

}  // namespace

TEST(example_survives_a_power_cycle) {
    if (!have_images({&kFlash, &kEeprom})) {
        return;
    }
    KeypadBus bus(kEeprom.value());
    const uint64_t serial = read_object(bus, kNode, 0x1018, 4);
    CHECK_EQ(apply(example(), bus, false), grayhill::exit_code::kOk);

    // Another keypad, powered up from what this one had stored the moment the tool was done: that is when somebody
    // pulls the plug.
    const TemporaryImage stored(bus.eeprom());
    KeypadBus again(stored.path);
    CHECK_EQ(read_object(again, kNode, 0x1800, 1), 0x40000506u);
    CHECK_EQ(read_object(again, kNode, 0x1400, 1), 0x40000507u);
    CHECK_EQ(read_object(again, kNode, 0x1401, 1), 0x40000508u);
    CHECK_EQ(read_object(again, kNode, 0x1800, 2), 0xFEu);
    CHECK_EQ(read_object(again, kNode, 0x1800, 5), 200u);
    CHECK_EQ(read_object(again, kNode, 0x2010, 2), 0xFEu);
    CHECK_EQ(read_object(again, kNode, 0x1017, 0), 0u);
    CHECK_EQ(read_object(again, kNode, 0x1018, 4), serial);
}

TEST(example_leaves_the_eeprom_of_a_configured_keypad) {
    if (!have_images({&kFlash, &kEeprom, &kConfigured})) {
        return;
    }
    KeypadBus bus(kEeprom.value());
    KeypadBus reference(kConfigured.value());
    CHECK_EQ(apply(example(), bus, false), grayhill::exit_code::kOk);

    // Two keypads have two serial numbers, and nothing else may differ: at every difference each holds the same byte
    // of its own.
    const uint64_t ours = read_object(bus, kNode, 0x1018, 4);
    const uint64_t theirs = read_object(reference, kNode, 0x1018, 4);
    const std::vector<uint8_t> after = bus.eeprom();
    const std::vector<uint8_t> wanted = common::read_file(kConfigured.value());
    CHECK_EQ(after.size(), wanted.size());
    size_t unexplained = 0;
    for (size_t i = 0; i < std::min(after.size(), wanted.size()); i++) {
        bool explained = after[i] == wanted[i];
        for (unsigned shift = 0; shift < 32; shift += 8) {
            explained |= after[i] == uint8_t(ours >> shift) && wanted[i] == uint8_t(theirs >> shift);
        }
        unexplained += explained ? 0 : 1;
    }
    CHECK_EQ(unexplained, 0u);
}

TEST(keypad_is_followed_to_another_node_id) {
    if (!have_images({&kFlash, &kEeprom})) {
        return;
    }
    KeypadBus bus(kEeprom.value());
    const std::string yaml = "current: {node_id: 0x0A, bitrate: 1000000}\ntarget: {node_id: 0x0B}\n";
    CHECK_EQ(apply(yaml, bus, false), grayhill::exit_code::kUsageError);  // LSS, and nobody said it is alone
    CHECK_EQ(apply(yaml, bus, true), grayhill::exit_code::kOk);

    const TemporaryImage stored(bus.eeprom());
    KeypadBus again(stored.path);
    CHECK_EQ(read_object(again, 0x0B, 0x1018, 1), 0x0307u);
}
