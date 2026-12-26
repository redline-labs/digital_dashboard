// The M150 to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one.
//
// Which FlexCAN drives which connector pair is not known; A, B, C are taken as CAN1, CAN2, CAN3.
#pragma once

#include <array>
#include <memory>

#include "host/board.h"
#include "m150/board/m150.h"
#include "m150/board/signals.h"
#include "m150/top/target.h"

namespace sim::m150 {

class M150Board final : public common::Board {
   public:
    explicit M150Board(const common::BoardSettings& settings);

    m150::Board& m150() {
        return *board_;
    }

    common::DebugTarget& target() override {
        return target_;
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    const common::Console* console() const override {
        return &console_;
    }
    nlohmann::json status() const override;

   private:
    common::Console console_{"m150"};  // eSCI A
    std::unique_ptr<m150::Board> board_;
    M150Target target_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"image", "A raw image of the internal flash (a kernel and an M1 application)", true},
});
inline constexpr auto kCanPorts =
    std::to_array<common::BoardCanPort>({{"CAN1", "can0"}, {"CAN2", ""}, {"CAN3", ""}});
static_assert(kCanPorts.size() == kCanPortCount);
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "m150",
    .summary = "A MoTeC M150 running an image built outside the tree",
    .options = kOptions,
    .can = kCanPorts,
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<M150Board>(settings);
    },
    .notes =
        "symbols takes the ELF files of the image (the kernel, the application). console has their log.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::m150
