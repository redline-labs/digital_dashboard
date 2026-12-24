#include "xc2300d/multican.h"

#include <algorithm>
#include <bit>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d {

namespace {

using common::CanFrame;

constexpr uint32_t kId = kCanBase + 0x08, kFdr = kCanBase + 0x0C, kList = kCanBase + 0x100, kMspnd = kCanBase + 0x140,
                   kMsid = kCanBase + 0x180, kMsimask = kCanBase + 0x1C0, kPanctrl = kCanBase + 0x1C4, kPanctrh = kCanBase + 0x1C6,
                   kMcr = kCanBase + 0x1C8, kMitr = kCanBase + 0x1CC;
// of a node, from kCanBase + 200h + 100h * n
constexpr uint32_t kNcr = 0x00, kNsr = 0x04, kNipr = 0x08, kNpcr = 0x0C, kNbtrl = 0x10, kNbtrh = 0x12, kNecnt = 0x14, kNfcr = 0x18;
// of a message object
constexpr uint32_t kMofcrl = 0x00, kMofcrh = 0x02, kMoiprl = 0x08, kMoamrl = 0x0C, kMoamrh = 0x0E, kModata = 0x10, kMoarl = 0x18,
                   kMoarh = 0x1A, kMostatl = 0x1C, kMostath = 0x1E;

constexpr uint16_t kInit = 0x0001, kTrie = 0x0002, kCce = 0x0040, kCalm = 0x0080;                      // NCR
constexpr uint16_t kTxok = 0x0008, kRxok = 0x0010;                                                     // NSR
constexpr uint16_t kRxie = 0x0001, kTxie = 0x0002, kOvie = 0x0004;                                      // MOFCRH
constexpr uint16_t kRxpnd = 0x0001, kTxpnd = 0x0002, kNewdat = 0x0008, kMsglst = 0x0010, kMsgval = 0x0020, kRtsel = 0x0040,
                   kRxen = 0x0080, kTxrq = 0x0100, kTxen = 0x0600, kDir = 0x0800;                      // MOSTATL
constexpr uint16_t kSendable = kMsgval | kTxrq | kTxen;

constexpr size_t kMaxIncoming = 1024;
constexpr unsigned kIntermission = 3;

model_gap::Once<8> gap;

constexpr uint32_t node_base(size_t node) {
    return kCanBase + 0x200 + uint32_t(0x100 * node);
}
constexpr uint32_t object_base(size_t object) {
    return kCanBase + 0x1000 + uint32_t(0x20 * object);
}

unsigned frame_bits(const CanFrame& f) {
    return (f.isExtended ? 67u : 47u) + 8u * common::classic_payload_bytes(f) - kIntermission;
}

// Lower wins the bus: base identifier, then a standard frame before an extended one, data before remote.
uint64_t priority(const CanFrame& f) {
    if (f.isExtended) {
        return (uint64_t(f.id >> 18) << 21) | (3ull << 19) | (uint64_t(f.id & 0x3FFFF) << 1) | (f.isRTR ? 1u : 0u);
    }
    return (uint64_t(f.id) << 21) | (f.isRTR ? 1ull << 20 : 0);
}

}  // namespace

MultiCan::MultiCan() : Device("soc.can", common::Timing::Timed) {
    for (size_t k = 0; k < nodes_.size(); k++) {
        nodes_[k].owner = this;
        nodes_[k].index = k;
    }
}

void MultiCan::attach_bus(size_t node, common::CanBus& bus) {
    nodes_.at(node).bus = &bus;
    bus.attach(nodes_.at(node));
}

void MultiCan::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    machine.claim_storage(kCanBase, kCanBase + 0x0E);
    machine.claim(kList, kList + 0x1E, *this, Access::Plain, Access::Device);
    machine.claim(kMspnd, kMspnd + 0x1E, *this, Access::Plain, Access::Device);
    machine.claim(kMsid, kMsid + 0x1E, *this, Access::Plain, Access::Device);
    machine.claim(kMsimask, kMitr + 2, *this, Access::Plain, Access::Device);
    for (size_t k = 0; k < nodes_.size(); k++) {
        machine.claim(node_base(k), node_base(k) + 0x1A, *this, Access::Plain, Access::Device);
    }
    for (size_t k = 0; k < kMessageObjects; k++) {
        // Looked at when a frame starts or ends; only the control register does something at once.
        machine.claim_storage(object_base(k), object_base(k) + kMoarh);
        machine.claim(object_base(k) + kMostatl, object_base(k) + kMostath, *this, Access::Plain, Access::Device);
    }
}

void MultiCan::reset() {
    for (Node& node : nodes_) {
        node.wire = Wire::Idle;
        node.event = kNever;
        node.free_at = 0;
        node.incoming.clear();
        set_reg(node_base(node.index) + kNcr, kInit);
        set_reg(node_base(node.index) + kNecnt + 2, 0x0060);
    }
    list_size_ = {};
    for (size_t k = 0; k < kMessageObjects; k++) {
        lists_[0][k] = uint8_t(k);
        set_object_reg(k, kMoamrl, 0xFFFF);
        set_object_reg(k, kMoamrh, 0x3FFF);
    }
    list_size_[0] = uint8_t(kMessageObjects);
    publish_lists();
    set_reg(kId, 0x2A01);
    for (size_t k = 0; k < 8; k++) {
        show_index(k);
    }
}

uint16_t MultiCan::object_reg(size_t object, uint32_t offset) const {
    return reg(object_base(object) + offset);
}

void MultiCan::set_object_reg(size_t object, uint32_t offset, uint16_t value) {
    set_reg(object_base(object) + offset, value);
}

void MultiCan::interrupt(unsigned line) {
    if (line < 8) {
        m().request(kNodeCan + line);
    }
}

// ---------------------------------------------------------------------------------------------- lists

void MultiCan::publish_lists() {
    for (uint32_t list = 0; list < lists_.size(); list++) {
        const auto& members = lists_[list];
        const size_t size = list_size_[list];
        const uint8_t first = size == 0 ? uint8_t{0} : members[0];
        const uint8_t last = size == 0 ? uint8_t{0} : members[size - 1];
        set_reg(kList + 4 * list, uint16_t(last << 8 | first));
        set_reg(kList + 4 * list + 2, uint16_t(size == 0 ? 0x0100 : size - 1));
        for (size_t k = 0; k < size; k++) {
            const size_t object = members[k];
            const uint8_t before = members[k == 0 ? k : k - 1];
            const uint8_t after = members[k + 1 == size ? k : k + 1];
            set_object_reg(object, kMostatl, uint16_t((object_reg(object, kMostatl) & 0x0FFF) | (list << 12)));
            set_object_reg(object, kMostath, uint16_t(after << 8 | before));
        }
    }
}

void MultiCan::move(size_t object, size_t list) {
    for (size_t from = 0; from < lists_.size(); from++) {
        const auto end = lists_[from].begin() + list_size_[from];
        const auto it = std::find(lists_[from].begin(), end, uint8_t(object));
        if (it != end) {
            std::copy(it + 1, end, it);
            list_size_[from]--;
        }
    }
    lists_[list][list_size_[list]++] = uint8_t(object);
}

void MultiCan::panel(uint16_t command) {
    const uint16_t arguments = reg(kPanctrh);
    const size_t object = arguments & 0xFF;
    const size_t list = arguments >> 8;
    constexpr uint16_t kError = 0x8000;
    switch (command & 0xFF) {
        case 0:
            break;
        case 1: {
            const bool allowed = std::ranges::all_of(nodes_, [this](const Node& n) {
                return (reg(node_base(n.index) + kNcr) & (kInit | kCce)) == (kInit | kCce);
            });
            if (allowed) {
                list_size_ = {};
                for (size_t k = 0; k < kMessageObjects; k++) {
                    move(k, 0);
                    set_object_reg(k, kMostatl, 0);
                }
            }
            set_reg(kPanctrh, allowed ? uint16_t{0} : kError);
            break;
        }
        case 2:
            if (object < kMessageObjects && list < lists_.size()) {
                move(object, list);
            } else {
                model_gap::warn(gap, 0, "xc2300d: CAN panel: no object {} or list {}", object, list);
            }
            break;
        case 3:
            if (list_size_[0] != 0 && list < lists_.size()) {
                const uint8_t taken = lists_[0][0];
                move(taken, list);
                set_reg(kPanctrh, taken);
            } else {
                set_reg(kPanctrh, kError);
            }
            break;
        default:
            model_gap::warn(gap, 1, "xc2300d: CAN panel command {}, not modelled", command & 0xFF);
            break;
    }
    publish_lists();
    set_reg(kPanctrl, 0);  // done at once: never busy
}

// ---------------------------------------------------------------------------------------------- the wire

bool MultiCan::online(const Node& node) const {
    return (reg(node_base(node.index) + kNcr) & kInit) == 0;
}

uint64_t MultiCan::bit_cycles(const Node& node) const {
    const uint16_t timing = reg(node_base(node.index) + kNbtrl);
    const uint32_t prescaler = ((timing & 0x3Fu) + 1) * ((timing & 0x8000) != 0 ? 8 : 1);
    const uint32_t quanta = 1 + ((timing >> 8 & 0xFu) + 1) + ((timing >> 12 & 7u) + 1);
    const uint16_t divider = reg(kFdr);
    const uint32_t step = divider & 0x3FF;
    double cycles = double(prescaler) * quanta;
    switch (divider >> 14) {
        case 1: cycles *= 1024.0 - step; break;
        case 2: cycles *= step == 0 ? 1024.0 : 1024.0 / step; break;
        default: break;
    }
    return uint64_t(cycles + 0.5);
}

uint32_t MultiCan::bit_rate(size_t node) const {
    const Node& n = nodes_.at(node);
    return online(n) ? uint32_t(m().cfg.clock_hz / bit_cycles(n)) : 0;
}

bool MultiCan::take(Node& node, const CanFrame& frame, const common::CanNode&, uint64_t now) {
    if (!online(node) || frame.isFD || node.incoming.size() >= kMaxIncoming) {
        node.missed++;
        return false;
    }
    sync(now);
    node.incoming.push_back(frame);
    arbitrate(node, now);
    m().reschedule(next_event());
    return true;
}

CanFrame MultiCan::frame_of(size_t object) const {
    CanFrame out;
    const uint32_t identifier = uint32_t(object_reg(object, kMoarh)) << 16 | object_reg(object, kMoarl);
    out.isExtended = (identifier >> 29 & 1) != 0;
    out.id = out.isExtended ? identifier & 0x1FFF'FFFF : identifier >> 18 & 0x7FF;
    out.isRTR = (object_reg(object, kMostatl) & kDir) == 0;
    out.len = std::min<uint8_t>(uint8_t(object_reg(object, kMofcrh) >> 8 & 0xF), 8);
    for (uint32_t k = 0; k < out.len && !out.isRTR; k++) {
        out.data[k] = uint8_t(object_reg(object, kModata + (k & ~1u)) >> (8 * (k & 1)));
    }
    return out;
}

// The lowest priority class first; in classes 1 and 3 the order of the list decides, in 2 the identifier.
size_t MultiCan::next_to_send(const Node& node) const {
    const auto& list = lists_[node.index + 1];
    size_t best = kMessageObjects;
    unsigned best_class = 4;
    uint64_t best_priority = 0;
    for (size_t k = 0; k < list_size_[node.index + 1]; k++) {
        const size_t object = list[k];
        if ((object_reg(object, kMostatl) & kSendable) != kSendable) {
            continue;
        }
        const unsigned priority_class = object_reg(object, kMoarh) >> 14;
        if (priority_class == 0) {
            continue;  // time triggered CAN's, which this part has not
        }
        const uint64_t bus_priority = priority(frame_of(object));
        if (priority_class < best_class || (priority_class == best_class && priority_class == 2 && bus_priority < best_priority)) {
            best = object;
            best_class = priority_class;
            best_priority = bus_priority;
        }
    }
    return best;
}

void MultiCan::arbitrate(Node& node, uint64_t now) {
    if (node.wire != Wire::Idle || !online(node)) {
        return;
    }
    const bool listens = (reg(node_base(node.index) + kNcr) & kCalm) != 0;
    const size_t ours = listens ? kMessageObjects : next_to_send(node);
    if (ours == kMessageObjects && node.incoming.empty()) {
        node.event = kNever;
        return;
    }
    if (now < node.free_at) {
        node.event = node.free_at;
        return;
    }
    if (ours != kMessageObjects) {
        node.on_wire = frame_of(ours);
    }
    if (ours != kMessageObjects && (node.incoming.empty() || priority(node.on_wire) < priority(node.incoming.front()))) {
        node.wire = Wire::Sending;
        node.sender = ours;
        // NEWDAT set again before the frame is out keeps the request
        set_object_reg(ours, kMostatl, uint16_t((object_reg(ours, kMostatl) & ~kNewdat) | kRtsel));
    } else {
        node.on_wire = node.incoming.front();
        node.incoming.pop_front();
        node.wire = Wire::Receiving;
    }
    node.event = now + frame_bits(node.on_wire) * bit_cycles(node);
}

void MultiCan::message_event(size_t object, bool sent) {
    const uint16_t pointers = object_reg(object, kMoiprl);
    const unsigned line = sent ? pointers >> 4 & 0xFu : pointers & 0xFu;
    const unsigned number = pointers >> 8;
    const unsigned select = reg(kMcr) >> 12;
    const unsigned position = ((line & select) << 4) | (number & (~(select << 4) & 0xFF));
    const uint32_t pending = kMspnd + position / 32 * 4 + (position & 16) / 8;
    set_reg(pending, uint16_t(reg(pending) | (1u << (position & 15))));
    show_index(position / 32);
    interrupt(line);
}

void MultiCan::show_index(size_t k) {
    const auto offset = uint32_t(4 * k);
    const uint32_t pending = uint32_t(reg(kMspnd + offset + 2) & reg(kMsimask + 2)) << 16 | (reg(kMspnd + offset) & reg(kMsimask));
    set_reg(kMsid + offset, uint16_t(std::countr_zero(pending)));  // 32: none
}

void MultiCan::finish(Node& node, uint64_t now) {
    const Wire was = node.wire;
    const uint32_t base = node_base(node.index);
    node.wire = Wire::Idle;
    node.event = kNever;
    node.free_at = now + kIntermission * bit_cycles(node);
    if (was == Wire::Sending) {
        const size_t object = node.sender;
        uint16_t status = object_reg(object, kMostatl);
        if ((status & (kMsgval | kRtsel)) == (kMsgval | kRtsel)) {
            status |= kTxpnd;
            if ((status & kNewdat) == 0) {
                status = uint16_t(status & ~kTxrq);
            }
            set_object_reg(object, kMostatl, status);
            if ((object_reg(object, kMofcrh) & kTxie) != 0) {
                message_event(object, true);
            }
        }
        set_reg(base + kNsr, uint16_t((reg(base + kNsr) & ~7) | kTxok));
        node.sent++;
        if (node.bus != nullptr) {
            node.bus->send(node, node.on_wire, now);
        }
    } else {
        set_reg(base + kNsr, uint16_t((reg(base + kNsr) & ~7) | kRxok));
        deliver(node, node.on_wire);
    }
    if ((reg(base + kNcr) & kTrie) != 0) {
        interrupt(reg(base + kNipr) >> 8 & 0xF);
    }
}

bool MultiCan::accepts(size_t object, const CanFrame& f) const {
    const uint16_t status = object_reg(object, kMostatl);
    // a receive object takes data frames, a transmit object remote ones
    if ((status & (kMsgval | kRxen)) != (kMsgval | kRxen) || ((status & kDir) != 0) != f.isRTR) {
        return false;
    }
    const uint32_t identifier = uint32_t(object_reg(object, kMoarh)) << 16 | object_reg(object, kMoarl);
    const uint32_t mask = uint32_t(object_reg(object, kMoamrh)) << 16 | object_reg(object, kMoamrl);
    const bool extended = (identifier >> 29 & 1) != 0;
    if ((mask >> 29 & 1) != 0 && extended != f.isExtended) {
        return false;
    }
    const uint32_t compared = f.isExtended ? 0x1FFF'FFFFu : 0x1FFC'0000u;
    const uint32_t received = f.isExtended ? f.id : f.id << 18;
    return ((identifier ^ received) & mask & compared) == 0;
}

void MultiCan::deliver(Node& node, const CanFrame& f) {
    const auto& list = lists_[node.index + 1];
    size_t object = kMessageObjects;
    unsigned best_class = 4;
    for (size_t k = 0; k < list_size_[node.index + 1]; k++) {
        const unsigned priority_class = object_reg(list[k], kMoarh) >> 14;
        if (priority_class < best_class && accepts(list[k], f)) {
            object = list[k];
            best_class = priority_class;
        }
    }
    if (object == kMessageObjects) {
        node.missed++;
        return;
    }
    if (f.isRTR) {
        model_gap::warn(gap, 2, "xc2300d: CAN: remote frame {:X} for a transmit object, not answered", f.id);
        return;
    }
    const uint16_t control = object_reg(object, kMofcrl);
    if ((control & 0xF) != 0) {
        model_gap::warn(gap, 3, "xc2300d: CAN object {} in mode {} (FIFO or gateway), used as a plain one", object, control & 0xF);
    }
    node.received++;
    const uint8_t length = std::min<uint8_t>(f.len, 8);
    const uint16_t function = object_reg(object, kMofcrh);
    set_object_reg(object, kMofcrh, uint16_t((function & 0xF0FF) | (length << 8)));
    for (uint32_t k = 0; k < 8; k += 2) {
        const auto byte = [&](size_t n) { return n < length ? f.data[n] : uint8_t{0}; };
        set_object_reg(object, kModata + k, uint16_t(byte(k) | byte(k + 1) << 8));
    }
    // the identifier received replaces the one waited for (the mask may have let another in)
    const uint32_t identifier = f.isExtended ? f.id | 1u << 29 : f.id << 18;
    set_object_reg(object, kMoarl, uint16_t(identifier));
    set_object_reg(object, kMoarh, uint16_t((object_reg(object, kMoarh) & 0xC000) | (identifier >> 16)));

    uint16_t status = object_reg(object, kMostatl);
    const bool overrun = (status & kNewdat) != 0;
    status = uint16_t(status | kRxpnd | kNewdat | kRtsel | (overrun ? kMsglst : 0));
    set_object_reg(object, kMostatl, status);
    if ((function & kRxie) != 0) {
        message_event(object, false);
    }
    if ((function & kOvie) != 0) {
        model_gap::warn(gap, 4, "xc2300d: CAN object {}: the overflow interrupt is not modelled", object);
    }
}

// ---------------------------------------------------------------------------------------------- time and registers

uint64_t MultiCan::next_event() const {
    return std::min(nodes_[0].event, nodes_[1].event);
}

void MultiCan::sync(uint64_t now) {
    for (Node& node : nodes_) {
        while (node.event <= now) {
            const uint64_t at = node.event;
            if (node.wire != Wire::Idle) {
                finish(node, at);
            }
            arbitrate(node, at);
        }
    }
}

void MultiCan::write(uint32_t address, uint16_t value, uint16_t mask) {
    const uint64_t now = m().now();
    if (address >= object_base(0)) {
        const size_t object = (address - object_base(0)) / 0x20;
        const bool sets = (address & 0x1F) == kMostath;
        const uint16_t bits = value & 0x0FFF;
        const uint16_t old = object_reg(object, kMostatl);
        const auto status = sets ? uint16_t(old | bits) : uint16_t(old & ~bits);
        set_object_reg(object, kMostatl, status);
        const size_t list = status >> 12;
        if (sets && (status & kSendable) == kSendable && list >= 1 && list <= kCanNodes) {
            arbitrate(nodes_[list - 1], now);
        }
        return;
    }
    if (address >= node_base(0)) {
        Node& node = nodes_[(address - node_base(0)) / 0x100];
        const uint32_t base = node_base(node.index);
        const uint16_t control = reg(base + kNcr);
        value = merged(address, value, mask);
        switch (address - base) {
            case kNcr:
                set_reg(address, value & 0x01DF);
                if ((control & ~value & kInit) != 0) {
                    // it joins after eleven recessive bits
                    node.free_at = now + 11 * bit_cycles(node);
                    SPDLOG_INFO("xc2300d: CAN node {} on the bus at {} bit/s", node.index, bit_rate(node.index));
                    if ((reg(base + kNpcr) & 0x0100) != 0) {
                        model_gap::warn(gap, 5, "xc2300d: CAN node {} in loop-back mode, on the bus instead", node.index);
                    }
                    arbitrate(node, now);
                } else if ((value & ~control & kInit) != 0) {
                    node.wire = Wire::Idle;  // a transfer under way is given up
                    node.event = kNever;
                    node.incoming.clear();
                }
                return;
            case kNsr: {
                // TXOK, RXOK and the list errors are cleared by a 0; LEC takes a 7
                const uint16_t old = reg(address);
                auto next = uint16_t(old & (value | ~0x0338));
                if ((value & 7) == 7) {
                    next |= 7;
                }
                set_reg(address, next);
                return;
            }
            case kNpcr: case kNbtrl: case kNbtrh: case kNecnt: case kNecnt + 2:
                if ((control & kCce) != 0) {
                    set_reg(address, value);
                }
                return;
            case kNfcr + 2:
                set_reg(address, value);
                if ((value & 0x40) != 0) {
                    model_gap::warn(gap, 6, "xc2300d: CAN node {}: the frame counter does not count", node.index);
                }
                return;
            default:
                set_reg(address, value);
                return;
        }
    }
    if (address >= kMspnd && address < kMspnd + 0x20) {
        set_reg(address, uint16_t(reg(address) & (value | ~mask)));  // cleared by a 0
        show_index((address - kMspnd) / 4);
        return;
    }
    switch (address) {
        case kMsimask: case kMsimask + 2:
            set_reg(address, merged(address, value, mask));
            for (size_t k = 0; k < 8; k++) {
                show_index(k);
            }
            return;
        case kPanctrl:
            if ((mask & 0xFF) != 0) {
                panel(value);
            }
            return;
        case kPanctrh: case kMcr:
            set_reg(address, merged(address, value, mask));
            return;
        case kMitr:
            for (unsigned line = 0; line < 8; line++) {
                if ((value >> line & 1) != 0) {
                    interrupt(line);
                }
            }
            return;
        default:
            return;  // the lists and the indices are read only
    }
}

void MultiCan::save(std::vector<uint8_t>& out) const {
    common::put_value(out, lists_);
    common::put_value(out, list_size_);
    for (const Node& node : nodes_) {
        common::put_value(out, node.wire);
        common::put_value(out, node.sender);
        common::put_value(out, node.on_wire);
        common::put_value(out, node.event);
        common::put_value(out, node.free_at);
        common::put_value(out, node.sent);
        common::put_value(out, node.received);
        common::put_value(out, node.missed);
        common::put_value(out, uint32_t(node.incoming.size()));
        for (const CanFrame& frame : node.incoming) {
            common::put_value(out, frame);
        }
    }
}

void MultiCan::load(const uint8_t*& in) {
    common::get_value(in, lists_);
    common::get_value(in, list_size_);
    for (Node& node : nodes_) {
        common::get_value(in, node.wire);
        common::get_value(in, node.sender);
        common::get_value(in, node.on_wire);
        common::get_value(in, node.event);
        common::get_value(in, node.free_at);
        common::get_value(in, node.sent);
        common::get_value(in, node.received);
        common::get_value(in, node.missed);
        uint32_t count = 0;
        common::get_value(in, count);
        node.incoming.clear();
        for (uint32_t k = 0; k < count; k++) {
            CanFrame frame;
            common::get_value(in, frame);
            node.incoming.push_back(frame);
        }
    }
}

}  // namespace sim::xc2300d
