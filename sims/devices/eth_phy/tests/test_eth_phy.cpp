#include "eth_phy/eth_phy.h"

#include <vector>

#include "mctest/test.h"

using namespace sim::devices;

TEST(eth_phy_identifies_itself_and_reports_a_negotiated_link) {
    EthPhy p("phy", 0x01410DD1);
    CHECK_EQ(p.read(phy::kId1), 0x0141u);
    CHECK_EQ(p.read(phy::kId2), 0x0DD1u);
    const uint16_t bmsr = p.read(phy::kBmsr);
    CHECK((bmsr & phy::kBmsrLink) != 0);
    CHECK((bmsr & phy::kBmsrAnComplete) != 0);
    CHECK((bmsr & 1u) != 0);  // extended registers
    CHECK_EQ(p.read(phy::kGbsr) & 0x0800u, 0x0800u);  // the partner does 1000BASE-T full duplex
    CHECK(p.read(phy::kAnlpar) != 0);
}

TEST(eth_phy_link_status_latches_low) {
    EthPhy p("phy", 0x00221622);
    p.set_link(false);
    p.set_link(true);
    CHECK((p.read(phy::kBmsr) & phy::kBmsrLink) == 0);  // it went down since the last read
    CHECK((p.read(phy::kBmsr) & phy::kBmsrLink) != 0);  // and is up now
    p.set_link(false);
    CHECK((p.read(phy::kBmsr) & (phy::kBmsrLink | phy::kBmsrAnComplete)) == 0);
    CHECK_EQ(p.read(phy::kAnlpar), 0u);
    CHECK_EQ(p.read(phy::kGbsr), 0u);
}

TEST(eth_phy_reset_and_restart_clear_themselves_and_read_only_stays) {
    EthPhy p("phy", 0x00221622, {{0x1F, 0x0018}});
    p.write(phy::kAnar, 0x0061);
    CHECK_EQ(p.read(phy::kAnar), 0x0061u);
    p.write(phy::kBmcr, phy::kBmcrAnEnable | phy::kBmcrAnRestart);
    CHECK_EQ(p.read(phy::kBmcr) & phy::kBmcrAnRestart, 0u);
    p.write(phy::kBmcr, phy::kBmcrReset);
    CHECK_EQ(p.read(phy::kBmcr) & phy::kBmcrReset, 0u);
    CHECK_EQ(p.read(phy::kAnar), 0x01E1u);  // back to its reset value
    p.write(phy::kId1, 0x1234);
    CHECK_EQ(p.read(phy::kId1), 0x0022u);
    CHECK_EQ(p.read(0x1F), 0x0018u);  // a fixed vendor register
    p.write(0x10, 0xBEEF);
    CHECK_EQ(p.read(0x10), 0xBEEFu);
    CHECK_EQ(p.read(0x30), p.read(0x10));  // five address bits

    std::vector<uint8_t> snap;
    p.save(snap);
    EthPhy q("phy", 0x00221622);
    const uint8_t* in = snap.data();
    q.load(in);
    CHECK_EQ(q.read(0x10), 0xBEEFu);
}
