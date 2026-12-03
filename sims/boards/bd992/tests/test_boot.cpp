// The vendor's firmware from a .timg boots through the whole chain: the BootROM's work, the FSBL, the boot monitor
// configuring the PL and inflating the application into DDR, and the jump to its entry. At the jump the inflated
// application must equal what the container's own stream inflates to, byte for byte: the monitor's inflate ran on
// this CPU model, so any wrong instruction in it shows here. Skipped without BD992_TIMG.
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
