// The vendor's firmware from a .timg boots through the whole chain: the BootROM's work, the FSBL, the boot monitor
// configuring the PL and inflating the application into DDR, and the jump to its entry. At the jump the inflated
// application must equal what the container's own stream inflates to, byte for byte: the monitor's inflate ran on
// this CPU model, so any wrong instruction in it shows here. Then the application must reach its steady state and
// stay there: every baseband epoch taken in time once its handler is installed (the OS ticks from it), the FFT
// sample DMA moving data, and neither core's watchdog expiring -- each of the three stopped the run before the board
// modelled what it waits for. Its Ethernet MAC is up too, configured from the link the PHY negotiated: with no PHY
// answering, the firmware resets one that is not there and waits on it for ever. Skipped without BD992_TIMG.
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "bd992/board/bd992.h"
#include "mctest/test.h"
#include "timg/timg.h"

using namespace sim;

TEST(bd992_boots_to_the_application) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    firmware::timg::Image image;
    CHECK(firmware::timg::parse(file, &image) == firmware::timg::Error::None);
    std::vector<uint8_t> app;
    CHECK(firmware::timg::inflate_app(image, file, &app) == firmware::timg::Error::None);

    bd992::Board b;
    b.install(file);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    b.soc.machine.watch_pc(image.sub.entry, true);
    const armv7::Stop stop = b.soc.machine.run_until(uint64_t(3 * bd992::kCoreHz));
    CHECK(stop.kind == armv7::StopKind::Watch);
    CHECK(b.soc.devcfg->pl_configured());
    CHECK(b.soc.devcfg->bitstream_bytes() > (1u << 20));
    CHECK(image.sub.entry >= bd992::kAppBase && image.sub.entry < bd992::kAppBase + app.size());
    CHECK(uint64_t(bd992::kAppBase) + app.size() <= bd992::kDdrBytes);
    size_t differ = 0;
    for (size_t k = 0; k < app.size(); ++k) {
        differ += b.soc.ddr[bd992::kAppBase + k] != app[k];
    }
    CHECK_EQ(differ, size_t(0));
}

TEST(bd992_application_reaches_its_steady_state) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    bd992::Board b;
    b.install_file(path);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    auto watchdog_fired = [&b](unsigned core) {
        uint32_t v = 0;
        CHECK(b.soc.machine.bus_read(zynq7000::map::kMpCore + 0x630, 4, &v, core));  // WDRSR, banked per core
        return v != 0;
    };
    // the epoch handler is installed a little after 4.6 s; epochs before it wait, as they would on a unit
    b.soc.machine.run_until(uint64_t(6 * bd992::kCoreHz));
    const uint64_t late = b.epoch->late();
    b.soc.machine.run_until(uint64_t(12 * bd992::kCoreHz));
    CHECK_EQ(b.epoch->late(), late);
    CHECK_EQ(b.epoch->epochs(), uint64_t{12000});
    CHECK(b.soc.dmac->bytes_moved() > 0);
    const uint32_t net_ctrl = b.soc.gem[0]->peek(zynq7000::gem::kNetCtrl, 4);
    CHECK((net_ctrl & (zynq7000::gem::kRxEn | zynq7000::gem::kTxEn)) == (zynq7000::gem::kRxEn | zynq7000::gem::kTxEn));
    CHECK((b.phy.read(devices::phy::kBmsr) & devices::phy::kBmsrAnComplete) != 0);
    CHECK(!watchdog_fired(0));
    CHECK(!watchdog_fired(1));
}

// Past the first minute: the receiver's time of day comes from the PL's millisecond clock, and a task measuring
// that clock's precision spins until it sees it move. With the clock held still, that task starved a core, a
// software watchdog halted the receiver at about 71 s, and the CPU watchdog expired after it.
TEST(bd992_application_runs_past_its_first_minute) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    bd992::Board b;
    b.install_file(path);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    auto watchdog_fired = [&b](unsigned core) {
        uint32_t v = 0;
        CHECK(b.soc.machine.bus_read(zynq7000::map::kMpCore + 0x630, 4, &v, core));  // WDRSR, banked per core
        return v != 0;
    };
    b.soc.machine.run_until(uint64_t(12 * bd992::kCoreHz));
    const uint64_t late = b.epoch->late();  // the epochs before the handler is installed
    b.soc.machine.run_until(uint64_t(85 * bd992::kCoreHz));
    CHECK(!watchdog_fired(0));
    CHECK(!watchdog_fired(1));
    CHECK_EQ(b.epoch->late(), late);  // and both cores still take the epoch
}
