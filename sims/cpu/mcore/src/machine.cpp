#include "mcore/machine.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "mcore/jit.h"
#include "mcore/mpu.h"
#include "mcore/recorder.h"

namespace sim::mcore {

namespace {

constexpr uint8_t kIdly4Holdoff = 4;  // instructions after an idly4 that no interrupt comes between (measured)

constexpr uint64_t whole_ticks_per_cycle(uint64_t tick_hz, uint64_t hz) {
    return std::max<uint64_t>(1, (tick_hz + hz / 2) / hz);
}

// The model charges for bringing these into step with the core.
constexpr bool is_interrupt(uint32_t number) {
    return number == vector::kInterrupt || number == vector::kFastInterrupt || number >= vector::kFirstExternal;
}

}  // namespace

// A device where it is mapped: what an access of the core is to the device and to the machine.
class MappedDevice final : public BusTarget {
   public:
    MappedDevice(Machine& machine, common::MmioDevice& device, uint32_t base, uint32_t offset)
        : m_(machine), device_(device), own_(dynamic_cast<Device*>(&device)), base_(base), offset_(offset) {
    }

    std::string_view name() const override {
        return device_.name();
    }
    uint32_t read(uint32_t offset, unsigned size) override {
        device_.sync(m_.now());
        bus_note::pending = 0;
        const uint32_t value = device_.read(offset_ + offset, size);
        if (bus_note::pending != 0) [[unlikely]] {
            report(offset, size, false);
        }
        m_.note_device_access(base_ + offset, size, false, value);
        m_.after_device_access(device_, own_, false, offset_ + offset);
        return value;
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        device_.sync(m_.now());
        m_.note_device_access(base_ + offset, size, true, value);
        bus_note::pending = 0;
        device_.write(offset_ + offset, size, value);
        if (bus_note::pending != 0) [[unlikely]] {
            report(offset, size, true);
        }
        m_.after_device_access(device_, own_, true, offset_ + offset);
    }
    uint32_t peek(uint32_t offset, unsigned size) {
        device_.sync(m_.now());
        const uint32_t value = device_.peek(offset_ + offset, size);
        bus_note::pending = 0;
        return value;
    }
    uint64_t read_stable_until(uint32_t offset, unsigned size) const {
        return own_ != nullptr ? own_->read_stable_until(offset_ + offset, size) : 0;
    }
    uint32_t base() const {
        return base_;
    }

   private:
    void report(uint32_t offset, unsigned size, bool write) {
        for (const BadAccessKind kind :
             {BadAccessKind::WiderThanRegister, BadAccessKind::PastBlock, BadAccessKind::BeyondRegisters}) {
            if (bus_note::has(kind)) {
                m_.mem.report(kind, write ? BadAccessReaction::Dropped : BadAccessReaction::ZeroFilled, base_ + offset,
                              size, write, device_.name());
            }
        }
        bus_note::pending = 0;
    }

    Machine& m_;
    common::MmioDevice& device_;
    Device* const own_;
    const uint32_t base_;
    const uint32_t offset_;
};

Machine::Machine(const MachineConfig& config)
    : cfg(config),
      cost(config.cost),
      decoded_(config.code_size / 2),
      pages_(MemoryMap::kProtectionPages, access::kAll) {
    clock_.ticks_per_cycle = whole_ticks_per_cycle(cfg.tick_hz, cfg.core_hz);
    mem.access_pc = &access_pc_;
    mem.on_code_write = [this](uint32_t address, unsigned size) { forget_ram_code(address, size); };
}

Machine::~Machine() = default;

// ---------------------------------------------------------------------- composition

void Machine::schedule(common::Timed& device) {
    switch (device.timing()) {
        case common::Timing::Passive:
            return;
        case common::Timing::Input:
            schedule_.insert(schedule_.begin() + std::ptrdiff_t(inputs_++), &device);
            break;
        case common::Timing::Timed:
            schedule_.push_back(&device);
            break;
    }
    left_due_.assign(schedule_.size(), {});
}

void Machine::add(std::shared_ptr<common::Timed> device) {
    if (auto* const mmio = dynamic_cast<common::MmioDevice*>(device.get())) {
        mmio->host = this;
    }
    if (auto* const own = dynamic_cast<Device*>(device.get())) {
        own->machine_ = this;
        own_devices_.push_back(own);
        own->core_clock_changed(now());  // (it could not know the clock before)
    }
    if (auto* const unit = dynamic_cast<Mpu*>(device.get())) {
        mpu_changed(unit);
    }
    schedule(*device);
    devices_.push_back(std::move(device));
}

void Machine::add(std::shared_ptr<common::MmioDevice> device, const Placement& placement) {
    if (placement.answered.empty()) {
        map(*device, placement.base, placement.size);
    }
    for (const OffsetRange& part : placement.answered) {
        map(*device, placement.base + part.begin, part.end - part.begin, part.begin);
    }
    for (const OffsetRange& range : placement.supervisor) {
        const uint32_t begin = placement.base + range.begin;
        const uint64_t end = uint64_t{placement.base} + range.end;
        supervisor_ranges_.push_back({.begin = begin,
                                      .end = end,
                                      .base = placement.base,
                                      .device = device.get(),
                                      .own = dynamic_cast<const Device*>(device.get())});
        for (uint64_t page = begin >> kPageShift; page <= (end - 1) >> kPageShift; page++) {
            supervisor_pages_.push_back(uint32_t(page));
        }
    }
    add(std::static_pointer_cast<common::Timed>(std::move(device)));
}

void Machine::map(common::MmioDevice& device, uint32_t base, uint32_t size, uint32_t offset) {
    mem.add_device(base, size, std::make_unique<MappedDevice>(*this, device, base, offset));
}

// ---------------------------------------------------------------------- code

void Machine::set_code(std::span<const uint8_t> code) {
    if (code.size() > cfg.code_size) {
        throw std::out_of_range("mcore: the code is larger than the code window");
    }
    code_.assign(code.begin(), code.end());
    code_scan_.reset();
    forget_decoded();
}

void Machine::patch_code(uint32_t pc, uint16_t word) {
    if (uint64_t{pc} + 2 > code_.size()) {
        throw std::out_of_range("mcore: a patch outside the code view");
    }
    store_be16(&code_[pc], word);
    code_scan_.forget(pc, pc + 2);
    decoded_[pc >> 1] = {};
    // (what the cost model makes of an instruction can depend on its neighbours)
    const uint32_t begin = pc - std::min(pc, kInstructionSize);
    blocks_.drop(begin, pc + 2 * kInstructionSize - begin);
}

void Machine::store_flash(uint32_t address, std::span<const uint8_t> bytes) {
    MemoryMap::Region* const flash = mem.rom_at(0);
    if (flash == nullptr || address >= flash->size || bytes.empty()) {
        return;
    }
    const size_t count = std::min<size_t>(bytes.size(), flash->size - address);
    std::copy_n(bytes.begin(), count, flash->bytes.begin() + address);
    if (address < code_.size()) {
        const size_t code_count = std::min<size_t>(count, code_.size() - address);
        std::copy_n(bytes.begin(), code_count, code_.begin() + address);
        code_scan_.forget(address, uint32_t(address + code_count));
    }
    const size_t end = std::min<size_t>((address + count + 1) >> 1, decoded_.size());
    for (size_t halfword = address >> 1; halfword < end; halfword++) {
        decoded_[halfword] = {};
    }
    // A block can have a literal from there in it, which is up to 1 KB behind its instruction.
    const uint32_t begin = address - std::min(address, 1024u);
    blocks_.drop(begin, uint32_t(address + count - begin));
}

void Machine::forget_decoded() {
    std::ranges::fill(decoded_, Insn{});
    for (auto& [base, page] : ram_code_) {
        page->fill({});
    }
    blocks_.drop_all();
}

const Insn* Machine::decoded(uint32_t pc) const {
    if ((pc & 1) != 0) {
        return nullptr;
    }
    const Insn* insn = nullptr;
    if (pc < cfg.code_size) [[likely]] {
        insn = &decoded_[pc >> 1];
    } else if (const auto page = ram_code_.find(pc & ~(MemoryMap::kPageSize - 1)); page != ram_code_.end()) {
        insn = &(*page->second)[(pc & (MemoryMap::kPageSize - 1)) >> 1];
    }
    return insn != nullptr && insn->op != Op::Undecoded ? insn : nullptr;
}

// Code outside the code window: in RAM. The MPU has the first word about it, then the bus.
const Insn* Machine::fetch_slow(uint32_t pc) {
    const uint32_t base = pc & ~(MemoryMap::kPageSize - 1);
    auto page = ram_code_.find(base);
    Insn* insn = nullptr;
    if (page != ram_code_.end()) {
        if ((pc & 1) != 0) {
            return fetch_error(pc);
        }
        insn = &(*page->second)[(pc - base) >> 1];
        if (insn->op != Op::Undecoded) [[likely]] {
            return insn;
        }
    }
    if (mpu_on_ && fetch_denied(pc)) {
        return nullptr;
    }
    if (pc >= Mpu::kCoreSpace) {  // the bus never ends it, and no exception comes (measured)
        pending = event(kBusHang, pc);
        return nullptr;
    }
    if ((pc & 1) != 0 || !mem.mapped(pc)) {
        return fetch_error(pc);
    }
    if (insn == nullptr) {
        page = ram_code_.emplace(base, std::make_unique<RamPage>()).first;
        mem.watch_code_page(base);
        if (jit_ != nullptr) {
            jit_->pages_changed();
        }
        insn = &(*page->second)[(pc - base) >> 1];
    }
    *insn = decode(mem.fetch16(pc), pc);
    return insn;
}

// The bus has nothing there, which is a transfer error, or the pc is odd. jmp, jsr, rte and rfi ignore bit 0 of where
// they go (measured): an odd pc comes only from the literal of a jmpi or jsri.
const Insn* Machine::fetch_error(uint32_t pc) {
    if ((pc & 1) != 0) {
        access_fault(vector::kMisaligned, AccessCause::None, pc, access::kExecute, pc);
        return nullptr;
    }
    access_fault(vector::kAccessError, AccessCause::None, pc, access::kExecute, pc);
    // If the MPU has no region for the next word, the fetch ahead of it leaves its cause in the status, and the
    // exception is still that of the transfer error (measured).
    const bool supervisor = (cpu.psr & psr::kS) != 0;
    if (mpu_on_ && mpu_->check((pc & ~3u) + 4, access::kExecute, supervisor) == AccessCause::NoRegion) {
        mpu_->record(AccessCause::NoRegion, pc, access::kExecute, supervisor);
    }
    return nullptr;
}

bool Machine::fetch_denied(uint32_t pc) {
    const AccessCause cause = mpu_->check(pc, access::kExecute, (cpu.psr & psr::kS) != 0);
    if (cause == AccessCause::None) {
        return false;
    }
    access_fault(vector::kAccessError, cause, pc, access::kExecute, pc);
    return true;
}

// A store beside the code, to a routine's data in the same page, leaves it as it is.
void Machine::forget_ram_code(uint32_t address, unsigned size) {
    // (64 bits: RAM can end at the top of the address space)
    for (uint64_t at = address & ~1u; at < uint64_t{address} + size; at += 2) {
        const uint32_t base = uint32_t(at) & ~(MemoryMap::kPageSize - 1);
        const auto page = ram_code_.find(base);
        if (page != ram_code_.end() && (*page->second)[(at - base) >> 1].op != Op::Undecoded) {
            page->second->fill({});
            blocks_.drop(base, MemoryMap::kPageSize);
        }
    }
}

// ---------------------------------------------------------------------- time

uint64_t Machine::cycles_at(uint64_t t) const {
    uint64_t core = clock_.base_cycles;
    if (t > clock_.base_time) {
        core += (t - clock_.base_time + clock_.ticks_per_cycle - 1) / clock_.ticks_per_cycle;
    }
    return std::max(cpu.cycles, (core * 100 + cfg.cycle_scale_percent - 1) / cfg.cycle_scale_percent);
}

void Machine::set_core_clock(uint64_t hz) {
    if (hz == 0) {
        throw std::invalid_argument("mcore: a core clock of 0 Hz");
    }
    const uint64_t ticks = whole_ticks_per_cycle(cfg.tick_hz, hz);
    if (cfg.tick_hz % hz != 0) {
        SPDLOG_WARN("mcore: a core clock of {} Hz does not divide the time base of {} Hz; the core runs at {} Hz", hz,
                    cfg.tick_hz, cfg.tick_hz / ticks);
    }
    if (ticks == clock_.ticks_per_cycle) {
        return;
    }
    const uint64_t t = now();
    for (const auto& device : devices_) {
        device->sync(t);
    }
    clock_ = {.base_time = t, .base_cycles = core_cycles(), .ticks_per_cycle = ticks};
    for (Device* const device : own_devices_) {
        device->core_clock_changed(t);
    }
    plan_changed();
    if (on_core_clock) {
        on_core_clock(core_hz());
    }
}

// The quantum in progress ends before the next instruction.
void Machine::plan_changed() {
    if (quantum_) {
        quantum_->stale = true;
    }
    irq_changed();
}

// The core does not run until `t`.
void Machine::advance_to(uint64_t t) {
    const uint64_t cycles = cycles_at(t);
    idle_cycles_ += cycles - cpu.cycles;
    cpu.cycles = cycles;
}

uint64_t Machine::earliest_event() const {
    uint64_t earliest = kNever;
    for (const common::Timed* const device : schedule_) {
        earliest = std::min(earliest, device->next_event());
    }
    return earliest;
}

// ---------------------------------------------------------------------- reset

void Machine::reset(uint32_t vbr) {
    const uint64_t t = now();
    quantum_.reset();
    for (const auto& device : devices_) {
        device->sync(t);
    }
    for (const auto& device : devices_) {
        device->reset();
    }
    const uint64_t cycles = cpu.cycles;  // (time goes on)
    cpu = {};
    cpu.cycles = cycles;
    cpu.cr[control::kVbr] = vbr;
    cpu.write_psr(psr::kS);
    cpu.pc = mem.read(vbr, 4) & ~1u;
    sleeping_ = false;
    spinning_ = false;
    bus_hung_ = false;
    interrupt_holdoff_ = 0;
    irq_check_ = true;
    notify_psr_change(PsrCause::Reset, cpu.pc);
}

void Machine::hold_reset() {
    const uint64_t t = now();
    quantum_.reset();
    for (const auto& device : devices_) {
        device->sync(t);
    }
    for (const auto& device : devices_) {
        device->reset();
    }
    powered = false;
}

void Machine::request_reset(uint8_t cause) {
    reset_request_ = cause;
    irq_check_ = true;
    pending = event(kResumeHere, 0);
}

// ---------------------------------------------------------------------- exceptions

void Machine::notify_psr_change(PsrCause cause, uint32_t pc, uint32_t vector, bool fast) {
    if (on_psr_change) [[unlikely]] {
        on_psr_change({.cause = cause, .psr = cpu.read_psr(), .pc = pc, .vector = vector, .fast = fast});
    }
}

void Machine::enter_exception(uint32_t number, bool fast, uint32_t return_pc) {
    const uint32_t old_psr = cpu.read_psr();
    cpu.cr[fast ? control::kFpsr : control::kEpsr] = old_psr;
    cpu.cr[fast ? control::kFpc : control::kEpc] = return_pc;

    const uint32_t entry_address = cpu.cr[control::kVbr] + 4 * number;
    const uint32_t entry = mem.read(entry_address, 4);
    const uint32_t handler = entry & ~1u;
    const Op first = decode(code16(handler), handler).op;  // (it matters to what the entry takes)
    cpu.cycles += cost.enter(entry_address, is_interrupt(number), first == Op::Jmp || first == Op::Jsr, handler);

    cpu.write_psr(psr_on_entry(old_psr, number, fast, entry));
    cpu.pc = handler;
    records_.exceptions[number & 127]++;
    exceptions_entered_++;
    notify_psr_change(PsrCause::Entry, return_pc, number, fast);
    if (on_exception) [[unlikely]] {
        on_exception(number, fast, return_pc);
    }
}

bool Machine::on_trap(CpuState&, uint32_t n, uint32_t& pc) {
    enter_exception(error_vector(vector::kTrap0 + n), false, pc);  // (an error too while they are disabled: measured)
    pc = cpu.pc;
    return true;
}

void Machine::on_privilege(CpuState&, uint32_t& pc) {
    records_.privilege_violations[pc]++;
    enter_exception(error_vector(vector::kPrivilege), false, pc);
    pc = cpu.pc;
}

bool Machine::on_special(CpuState&, Op op, uint32_t& pc) {
    if (op == Op::Bkpt) {
        enter_exception(error_vector(vector::kBreakpoint), false, pc);
        pc = cpu.pc;
        return true;
    }
    pending = event(kSleep, pc);
    return false;
}

bool Machine::on_rte(CpuState& s, bool fast, uint32_t& pc) {
    const uint32_t saved = s.cr[fast ? control::kFpsr : control::kEpsr];
    pc = s.cr[fast ? control::kFpc : control::kEpc] & ~1u;
    s.write_psr(saved & psr::kWritable);
    notify_psr_change(PsrCause::Return, pc, 0, fast);
    if (on_return) [[unlikely]] {
        on_return(fast, pc);
    }
    // A trace exception that was still to come does so now, before the instruction there (measured).
    if ((saved & psr::kTp) != 0) {
        records_.trace_count++;
        enter_exception(error_vector(vector::kTrace), false, pc);
        pc = cpu.pc;
    }
    look_after_psr_write(kResumeHere, 0);
    return false;
}

// What an instruction that wrote the PSR enables comes one instruction later, or two where code runs ahead of its
// stores (measured).
void Machine::look_after_psr_write(uint8_t detail, uint32_t pc) {
    if (!looked_in_place()) {
        interrupt_holdoff_ = std::max<uint8_t>(interrupt_holdoff_, runs_ahead_of_stores() ? 2 : 1);
        pending = event(detail, pc);
    }
}

void Machine::on_mtcr(CpuState&, uint32_t n, uint32_t, uint32_t pc) {
    if (n == control::kPsr) {
        notify_psr_change(PsrCause::Write, pc);
        look_after_psr_write(kResumeNext, pc);
    }
}

void Machine::on_psr(CpuState& s, bool set, uint32_t flags, uint32_t pc) {
    const uint32_t enables = psr_enables(flags);
    s.psr = set ? s.psr | enables : s.psr & ~enables;
    notify_psr_change(PsrCause::Flags, pc);
    if (set && enables != 0) {
        look_after_psr_write(kResumeNext, pc);
    }
}

void Machine::on_idly4(uint32_t pc) {
    // Code that runs ahead of its stores takes a request before the idly4 that comes while it runs, or that only the
    // second instruction after a write of the PSR held back still (measured).
    if (runs_ahead_of_stores() && interrupt_holdoff_ <= 1 && enabled_request()) {
        interrupt_holdoff_ = 0;
        pending = event(kResumeNext, pc - kInstructionSize);
        return;
    }
    interrupt_holdoff_ = std::max(interrupt_holdoff_, kIdly4Holdoff);
    pending = event(kResumeNext, pc);
}

uint32_t Machine::line_fetched_before_a_store() const {
    if (!runs_ahead_of_stores() || (access_pc_ & (cache::kLineBytes - 1)) < cost.cfg.prefetch_from) {
        return InterruptController::kNoLine;
    }
    const uint32_t next = (access_pc_ | (cache::kLineBytes - 1)) + 1;
    const bool fetched = cost.cacheable(next) && (cost.ways_holding(next) & cost.instruction_ways()) == 0;
    return fetched ? next >> cache::kLineShift : InterruptController::kNoLine;
}

// The line has been entered, or a change of flow has left it aside.
void Machine::after_instruction_with_a_store_behind_a_line(uint32_t pc, uint32_t line) {
    const uint32_t at = pc >> cache::kLineShift;
    if (at == line) {
        intc_->line_fetched(cost.fetch_wait_of_last_instruction() * ticks_per_core_cycle());
    } else if (at + 1 != line) {
        intc_->line_fetched(0);
    }
}

InterruptController::Request Machine::enabled_request() const {
    const InterruptController::Request request = intc_ != nullptr ? intc_->request() : InterruptController::Request{};
    const uint32_t enables = request.fast ? psr::kFe : psr::kEe | psr::kIe;
    return request && (cpu.psr & enables) == enables ? request : InterruptController::Request{};
}

void Machine::take_interrupt() {
    irq_check_ = false;
    if (const InterruptController::Request request = enabled_request()) {
        enter_exception(request.vector, request.fast, cpu.pc);
        sleeping_ = false;
        spinning_ = false;
    }
}

bool Machine::is_flow_instruction(uint32_t pc) const {
    switch (decode(code16(pc), pc).op) {
        case Op::Bt: case Op::Bf: case Op::Br: case Op::Bsr: case Op::Jmp: case Op::Jsr: case Op::Jmpi: case Op::Jsri:
        case Op::Dispatch:
            return true;
        case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv:
        case Op::Ldq: case Op::Stq: case Op::Ldm: case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct:
        case Op::Incf: case Op::Ff1: case Op::Brev: case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth:
        case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf:
        case Op::Abs: case Op::Not: case Op::Movt: case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc:
        case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mfcr:
        case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr: case Op::Rsub: case Op::Ixw: case Op::And:
        case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or:
        case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski:
        case Op::Divu: case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti:
        case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc:
        case Op::Lsri: case Op::Movi: case Op::Mulsh: case Op::Loopt: case Op::Lrw: case Op::Ld: case Op::St:
        case Op::Ldb: case Op::Stb: case Op::Ldh: case Op::Sth: case Op::Count_:
            return false;
    }
    return false;
}

// The trace exception after an instruction that began in a trace mode, also if it ended the mode, unless it took an
// exception itself. rte and rfi are not traced so: what they restore says how it goes on. Before a fetch from an odd pc
// that one's exception comes instead. (All measured.)
void Machine::trace_after(const Quantum& planned) {
    if (exceptions_entered_ != planned.trace_exceptions || (cpu.pc & 1) != 0) {
        return;
    }
    const Op op = decode(code16(planned.trace_pc), planned.trace_pc).op;
    if (op == Op::Rte || op == Op::Rfi) {
        return;
    }
    const uint32_t mode = planned.trace >> psr::kTraceShift;
    if (mode == 1 || (mode == 3 && is_flow_instruction(planned.trace_pc))) {
        records_.trace_count++;
        enter_exception(error_vector(vector::kTrace), false, cpu.pc);
    }
}

// ---------------------------------------------------------------------- the run loop

// An instruction that may let an interrupt in, or moved an event, ends the quantum for a look at it. Most looks find
// nothing: no device is due (the quantum runs to the earliest event), nothing is requested that is enabled, and the
// next quantum would end where this one does. Then the look is made here, and the quantum goes on. Not where the loop
// has more to do there.
bool Machine::looked_in_place() {
    const bool plain = in_run_ && quantum_ && !quantum_->waits && quantum_->trace == 0 && !quantum_->stale &&
                       quantum_->event_at == quantum_->planned_event_at;
    const bool nothing_else = pending.kind == StopKind::None && reset_request_ == 0 && !single_instruction_ &&
                              interrupt_holdoff_ == 0 && !break_requested_ && (cpu.psr & psr::kTm) == 0;
    const bool runs = powered && !sleeping_ && !spinning_ && !bus_hung_;
    const uint64_t t = now();
    if (!plain || !nothing_else || !runs || quantum_->event_at <= t || t >= run_until_ || enabled_request()) {
        return false;
    }
    irq_check_ = false;
    std::ranges::fill(left_due_, LeftDue{});
    return true;
}

// The event to plan for, of a device that its sync left due. Once that is normal: it deals with an event at `t` when
// time has passed it, and the quantum is one instruction long. A device that stays due with the same event would make
// every quantum so: an error of the model, said once and planned past.
uint64_t Machine::planned_due_event(size_t index, uint64_t event, uint64_t t) {
    LeftDue& left = left_due_[index];
    if (!(left.at < t && left.event == event)) {
        left = {.at = t, .event = event};
        return event;
    }
    const common::Timed* const device = schedule_[index];
    if (std::ranges::find(reported_stuck_, device) == reported_stuck_.end()) {
        reported_stuck_.push_back(device);
        SPDLOG_ERROR("{}: its event at {} stays due after it was synced to {} and {}: planned past", device->name(),
                     event, left.at, t);
    }
    return kNever;
}

// Syncs every device that is due, again if another has moved its event meanwhile. Returns the next event.
uint64_t Machine::sync_due(uint64_t t) {
    synced_events_.assign(schedule_.size(), kNever);
    for (;;) {
        bool synced = false;
        uint64_t next = kNever;
        for (size_t i = 0; i < schedule_.size(); i++) {
            uint64_t event = schedule_[i]->next_event();
            if (event <= t && event != synced_events_[i]) {
                schedule_[i]->sync(t);
                event = schedule_[i]->next_event();
                synced_events_[i] = event;
                synced = true;
            }
            if (event > t) [[likely]] {
                left_due_[i] = {};
            } else {
                event = planned_due_event(i, event, t);
            }
            next = std::min(next, event);
        }
        if (!synced) {
            return next;
        }
    }
}

// With nothing to run there is no quantum, and time has passed instead.
void Machine::plan_quantum(uint64_t t, uint64_t until) {
    const uint64_t next = sync_due(t);
    if (!powered) {
        advance_to(std::min(until, std::max(next, t + 1)));
        return;
    }

    Quantum planned{.event_at = next, .planned_event_at = next};
    if (!bus_hung_) {
        if (sleeping_ || spinning_) {
            interrupt_holdoff_ = 0;  // (no instruction runs to end it)
        }
        if (interrupt_holdoff_ == 0) [[likely]] {
            take_interrupt();
        }
    }
    if (bus_hung_ || sleeping_ || spinning_) {
        planned.waits = true;
        planned.end = std::max(next == kNever ? until : next, t + 1);
        quantum_ = planned;
        return;
    }

    constexpr uint64_t kLongest = uint64_t{1} << 20;
    uint64_t cycles = kLongest;
    if (next != kNever) {
        cycles = next > t ? std::clamp<uint64_t>(cycles_at(next) - cpu.cycles, 1, kLongest) : 1;
    }
    planned.trace = cpu.psr & psr::kTm;
    planned.trace_pc = cpu.pc;
    planned.trace_exceptions = exceptions_entered_;
    const bool store_waits =
        runs_ahead_of_stores() && intc_ != nullptr && intc_->store_behind_line() != InterruptController::kNoLine;
    if (planned.trace != 0 || interrupt_holdoff_ != 0 || store_waits) [[unlikely]] {
        planned.one_instruction = true;
        cycles = 1;
    }
    planned.end = cpu.cycles + cycles;
    quantum_ = planned;
}

template <bool kObserved>
Stop Machine::run_engine(uint64_t limit, bool one_instruction) {
    if (one_instruction) {
        return interpret_one<kObserved>(cpu, *this, cpu.pc);
    }
    // For one cycle it is not worth setting up anything else.
    const Engine engine = limit == cpu.cycles + 1 ? Engine::Interpreter : cfg.engine;
    switch (engine) {
        case Engine::Interpreter:
            return interpret<kObserved>(cpu, *this, cpu.pc, limit);
        case Engine::Jit:
            if (jit_runs()) {
                return jit_->run(limit);
            }
            [[fallthrough]];
        case Engine::Block:
            return run_blocks<kObserved>(cpu, *this, cpu.pc, limit);
    }
    return {};
}

// Who hears of every instruction does not hear of native ones.
bool Machine::jit_runs() {
    if (on_instruction || recorder_ != nullptr || jit_refused_) {
        return false;
    }
    if (jit_ == nullptr) {
        std::unique_ptr<jit::JitEngine> engine = jit::JitEngine::make(*this);
        jit_ = engine.get();
        jit_refused_ = engine == nullptr;
        blocks_.set_attachment(std::move(engine));
    }
    return !jit_refused_;
}

Stop Machine::run_engine(uint64_t limit, bool one_instruction) {
    return observed() ? run_engine<true>(limit, one_instruction) : run_engine<false>(limit, one_instruction);
}

// True: the run goes on.
bool Machine::handle_stop(const Stop& stop, const Quantum& planned) {
    switch (stop.kind) {
        case StopKind::Event:
            if (stop.detail == kAccessFault) {
                pending = {};
                enter_exception(fault_vector_, false, stop.pc);
                return true;
            }
            if (stop.detail != kResumeNext && stop.detail != kResumeHere && stop.detail != kSleep) {
                return false;
            }
            if (stop.detail != kResumeHere) {
                cpu.pc = stop.pc + kInstructionSize;
            }
            sleeping_ = stop.detail == kSleep;
            irq_check_ = true;
            if (planned.trace != 0 && !sleeping_) [[unlikely]] {
                trace_after(planned);
            }
            return true;
        case StopKind::Fetch: {
            const uint8_t why = pending.kind == StopKind::Event ? pending.detail : uint8_t{0};
            pending = {};
            if (why == kBusHang) {
                cpu.pc = stop.pc;
                bus_hung_ = true;
                irq_check_ = true;
                return true;
            }
            if (why == kAccessFault) {
                enter_exception(fault_vector_, false, stop.pc);
                return true;
            }
            return false;
        }
        case StopKind::Halt:
            if (records_.first_spin.at == kNever) {
                records_.first_spin = {.at = now(), .pc = stop.pc};
            }
            cpu.pc = stop.pc;
            spinning_ = true;
            irq_check_ = true;
            return true;
        case StopKind::Unsupported:
            records_.illegal_count++;
            enter_exception(
                error_vector(is_accelerator_word(stop.word) ? vector::kAccelerator : vector::kIllegal), false, stop.pc);
            return true;
        case StopKind::DivideByZero:
            enter_exception(error_vector(vector::kDivideByZero), false, stop.pc);
            return true;
        case StopKind::None:
        case StopKind::Limit:
            break;
    }
    return false;
}

common::Stop Machine::run_until(uint64_t until) {
    sync_map();
    // What came from outside since the last call ends the quantum if it moved an event or an interrupt, as it would if
    // it had come from a device.
    if (quantum_ && (outside_irq_change_ || earliest_event() < quantum_->event_at)) {
        quantum_.reset();
    }
    outside_irq_change_ = false;
    const bool outer_in_run = in_run_;  // (a hook can run the machine)
    const uint64_t outer_until = run_until_;
    in_run_ = true;
    run_until_ = until;
    const common::Stop stop = run_quanta(until);
    in_run_ = outer_in_run;
    run_until_ = outer_until;
    return stop;
}

common::Stop Machine::run_quanta(uint64_t until) {
    const auto stopped = [this](common::StopKind kind) { return common::Stop{.kind = kind, .pc = cpu.pc}; };
    for (;;) {
        const uint64_t t = now();
        if (reset_request_ != 0) {
            quantum_.reset();
            if (const uint8_t cause = std::exchange(reset_request_, uint8_t{0}); on_reset_request) {
                on_reset_request(cause);
            }
            continue;
        }
        if (exit_requested_.load(std::memory_order_relaxed)) [[unlikely]] {
            return stopped(common::StopKind::Exit);
        }
        if (break_requested_) [[unlikely]] {
            break_requested_ = false;
            return stopped(common::StopKind::Break);
        }
        if (t >= until) {
            return stopped(common::StopKind::Limit);
        }
        if (!quantum_) {
            // (planning can take time, an interrupt's entry, or raise a request: all of the above is looked at again)
            plan_quantum(t, until);
            continue;
        }

        const Quantum planned = *quantum_;
        if (planned.waits) {
            advance_to(std::min(planned.end, until));
            if (now() >= planned.end) {
                quantum_.reset();
            }
            continue;
        }

        // (a run that ends inside the quantum goes on with it the next time)
        uint64_t limit = std::min(planned.end, cycles_at(until));
        const bool one_instruction = single_instruction_ || planned.one_instruction;
        if (one_instruction) [[unlikely]] {
            limit = std::min(limit, cpu.cycles + 1);
        }

        pending = {};
        const uint64_t cycles_before = cpu.cycles;
        const uint8_t holdoff_before = interrupt_holdoff_;
        const uint32_t behind_line =
            one_instruction && intc_ != nullptr ? intc_->store_behind_line() : InterruptController::kNoLine;
        const Stop stop = run_engine(limit, one_instruction);
        const bool broke = stop.kind == StopKind::Event && stop.detail == kBreakHere;
        if (stop.kind == StopKind::Limit || broke) {
            cpu.cycles--;  // of the instruction that did not run
        }

        // (one that took no cycle has run all the same)
        const bool ran = cpu.cycles != cycles_before || (one_instruction && stop.kind == StopKind::Limit);
        if (holdoff_before != 0 && ran && interrupt_holdoff_ == holdoff_before) [[unlikely]] {
            // A jsri counts as two where code runs ahead of its stores (measured).
            const bool two =
                runs_ahead_of_stores() && decode(code16(planned.trace_pc), planned.trace_pc).op == Op::Jsri;
            interrupt_holdoff_ = uint8_t(interrupt_holdoff_ - std::min<unsigned>(interrupt_holdoff_, two ? 2 : 1));
        }
        if (behind_line != InterruptController::kNoLine && ran) [[unlikely]] {
            after_instruction_with_a_store_behind_a_line(planned.trace_pc, behind_line);
        }
        if (on_quantum) [[unlikely]] {
            on_quantum(stop);
        }

        const bool cut_short =
            (stop.kind == StopKind::Limit && cpu.cycles < planned.end && !planned.one_instruction) || broke;
        if (!cut_short) {
            quantum_.reset();
        }
        if (broke) {
            return stopped(break_is_watch_ ? common::StopKind::Watch : common::StopKind::Break);
        }
        if (stop.kind == StopKind::Limit) {
            if (planned.trace != 0) [[unlikely]] {
                trace_after(planned);
            }
        } else if (!handle_stop(stop, planned)) {
            return {.kind = common::StopKind::Illegal, .pc = stop.pc, .detail = stop.detail};
        }
        if (single_instruction_) [[unlikely]] {
            stepped_ = true;
            return stopped(common::StopKind::Limit);
        }
    }
}

common::Stop Machine::step_instruction(uint64_t until, bool& executed) {
    single_instruction_ = true;
    stepped_ = false;
    common::Stop stop = run_until(until);
    if (stop.kind == common::StopKind::Watch) {
        skip_pc_once(stop.pc);
        stop = run_until(until);
    }
    single_instruction_ = false;
    executed = stepped_;
    return stop;
}

// ---------------------------------------------------------------------- polling loops

void Machine::poll_iterated(const PollStart& start, CpuState& s, const Block& block, uint64_t limit) {
    // One access to a device in the pass: the load's.
    if (records_.device_accesses != start.device_accesses + 1) {
        return;
    }
    block.native.declined = true;  // (the JIT would run every pass)

    const Insn& load = block.insns[0];
    const uint32_t address = s.r[load.y] + load.imm;
    const unsigned size = load.size;
    const bool repeats = s.c == start.c && s.r == start.r && CostHistory::of(cost.state) == start.cost;
    const bool every_pass_matters = on_instruction || recorder_ != nullptr || !bus_errors_.empty() ||
                                    (pages_[address >> kPageShift] & kSlow) != 0;
    if (!repeats || every_pass_matters || pending.kind != StopKind::None || address % size != 0) {
        return;
    }
    const auto* const device = dynamic_cast<const MappedDevice*>(mem.device_at(address));
    if (device == nullptr) {
        return;
    }

    // The k-th skipped pass starts at end + (k - 1) * pass and reads `read_at` cycles into it. Each has to end before
    // the limit, so that all its instructions start within it (a folded branch takes nothing, and starts at the pass's
    // end), and to read before the register can change.
    const uint64_t until = device->read_stable_until(address - device->base(), size);
    const uint64_t pass = s.cycles - start.cycles;
    const uint64_t end = s.cycles;
    const uint64_t read_at = device_access_cycles_ - start.cycles;
    if (until == 0 || pass == 0 || limit <= end) {
        return;
    }
    uint64_t passes = (limit - 1 - end) / pass;
    if (until != kNever) {
        const uint64_t changed = cycles_at(until);
        const uint64_t first_read = end + read_at;
        passes = changed <= first_read ? 0 : std::min(passes, (changed - first_read - 1) / pass + 1);
        while (passes > 0 && time_of(core_cycles_of(first_read + (passes - 1) * pass)) >= until) {
            passes--;
        }
    }
    if (passes == 0) {
        return;
    }

    // Who hears of accesses hears of every pass's, at its time.
    if (on_read || address < snoop_below_ || on_device_access) {
        const uint32_t value = device_access_value_;
        const uint32_t pc = access_pc_;
        for (uint64_t k = 1; k <= passes; k++) {
            s.cycles = start.cycles + k * pass + read_at;
            if (on_read) {
                on_read(address, size, pc);
            }
            note_device_access(address, size, false, value);
            if (address < snoop_below_) {
                snoop_(address, size, value);
            }
        }
    } else {
        records_.device_accesses += passes;
    }
    s.cycles = end + passes * pass;
    skipped_passes_ += passes;
}

// ---------------------------------------------------------------------- debugging

void Machine::flag_pc(uint32_t pc, uint8_t flag) {
    if (pc >= cfg.code_size) {
        throw std::out_of_range("mcore: a watch outside the code window");
    }
    pc_flags_.resize(cfg.code_size / 2);
    pc_flags_[pc >> 1] |= flag;
    blocks_.drop(pc, 2);  // (it starts a block of its own)
}

void Machine::on_pc(uint32_t pc, PcHook hook) {
    flag_pc(pc, kPcHook);
    pc_hooks_[pc & ~1u].push_back(std::move(hook));
}

void Machine::set_pc(uint32_t pc) {
    cpu.pc = pc & ~1u;
    sleeping_ = false;
    spinning_ = false;
}

void Machine::watch_pc(uint32_t pc, bool on) {
    if (on) {
        flag_pc(pc, kPcWatch);
    } else if (pc_watched(pc)) {
        pc_flags_[pc >> 1] = uint8_t(pc_flags_[pc >> 1] & ~kPcWatch);
        blocks_.drop(pc, 2);
    }
}

void Machine::request_break() {
    break_requested_ = true;
    break_is_watch_ = false;
    if (in_run_ && !observed()) {
        plan_changed();
    }
}

// True: a watch stops the run here.
bool Machine::at_flagged_pc(uint32_t pc) {
    bool resumed = false;
    if (break_resume_ && cpu.cycles >= break_resume_->cycles) {
        resumed = pc == break_resume_->pc && cpu.cycles == break_resume_->cycles;
        break_resume_.reset();
    }
    const uint8_t flags = pc_flags_[pc >> 1];
    if ((flags & kPcHook) != 0 && !resumed) {
        for (const PcHook& hook : pc_hooks_[pc]) {
            hook(*this, pc);
        }
        note_moved_event(earliest_event());  // (what it did to a device came from outside)
    }
    if ((flags & kPcWatch) == 0) {
        return false;
    }
    const bool skipped = skip_pc_ == pc;
    skip_pc_.reset();
    return !skipped;
}

bool Machine::before(uint32_t pc) {
    const bool watched = pc_watched(pc) && at_flagged_pc(pc);
    if (watched || break_requested_) [[unlikely]] {
        break_is_watch_ = watched && !break_requested_;
        break_requested_ = false;
        break_resume_ = {.pc = pc, .cycles = cpu.cycles};
        pending = event(kBreakHere, pc);
        return false;
    }
    if (on_instruction) {
        on_instruction(pc);
    }
    if (recorder_ != nullptr) {
        if (const Insn* const insn = decoded(pc)) {
            recorder_->executes(pc, *insn);
        }
    }
    return true;
}

void Machine::branched(uint32_t pc, bool taken) {
    if (recorder_ != nullptr) {
        recorder_->branches(pc, taken);
    }
}

void Machine::jumped(uint32_t pc, Op, uint32_t to) {
    if (recorder_ != nullptr) {
        if (const Insn* const insn = decoded(pc)) {
            // (from memory alone: a read of a device's registers would change the run)
            const uint32_t before = to - kInstructionSize;
            const bool in_memory =
                mem.direct_read_byte(before) != nullptr && mem.direct_read_byte(before + 1) != nullptr;
            recorder_->jumps(pc, *insn, to, in_memory ? decode(code16(before), before).op : Op::Undecoded);
        }
    }
}

void Machine::record_access(uint32_t pc, uint32_t address, unsigned size, bool write) {
    if (const Insn* const insn = decoded(pc)) {
        recorder_->accesses(pc, *insn, address, uint8_t(size), write);
    }
}

void Machine::record(Recorder* recorder) {
    recorder_ = recorder;
}

// ---------------------------------------------------------------------- snapshots

void Machine::save_memory(std::vector<uint8_t>& out) const {
    mem.save(out);
    for (const auto& device : devices_) {
        device->save(out);
    }
}

void Machine::load_memory(const std::vector<uint8_t>& saved) {
    const uint8_t* in = saved.data();
    mem.load(in);
    for (const auto& device : devices_) {
        device->load(in);
    }
    if (in != saved.data() + saved.size()) {
        throw std::runtime_error("mcore: the snapshot is another machine's");
    }
}

Machine::Snapshot Machine::snapshot() const {
    Snapshot s{.cpu = cpu,
               .cost = cost.state,
               .memory = {},
               .clock = clock_,
               .idle_cycles = idle_cycles_,
               .quantum = quantum_,
               .break_resume = break_resume_,
               .irq_check = irq_check_,
               .interrupt_holdoff = interrupt_holdoff_,
               .reset_request = reset_request_,
               .exceptions_entered = exceptions_entered_,
               .powered = powered,
               .sleeping = sleeping_,
               .spinning = spinning_,
               .bus_hung = bus_hung_,
               .bus_errors_left = {},
               .records = records_,
               .bad_accesses = mem.bad_accesses};
    save_memory(s.memory);
    for (const BusError& error : bus_errors_) {
        s.bus_errors_left.push_back(error.left);
    }
    return s;
}

void Machine::restore(const Snapshot& s) {
    cpu = s.cpu;
    clock_ = s.clock;  // (first: devices work out their state from it)
    load_memory(s.memory);
    restore_cost_state(s.cost);
    idle_cycles_ = s.idle_cycles;
    quantum_ = s.quantum;
    break_resume_ = s.break_resume;
    irq_check_ = !s.quantum || s.irq_check;
    interrupt_holdoff_ = s.interrupt_holdoff;
    reset_request_ = s.reset_request;
    exceptions_entered_ = s.exceptions_entered;
    powered = s.powered;
    sleeping_ = s.sleeping;
    spinning_ = s.spinning;
    bus_hung_ = s.bus_hung;
    records_ = s.records;
    mem.bad_accesses = s.bad_accesses;
    for (size_t i = 0; i < std::min(bus_errors_.size(), s.bus_errors_left.size()); i++) {
        bus_errors_[i].left = s.bus_errors_left[i];
    }
    outside_irq_change_ = false;
    break_requested_ = false;
    for (auto& [base, page] : ram_code_) {
        page->fill({});
        blocks_.drop(base, MemoryMap::kPageSize);
    }
}

// Runs `reads`, and puts back all that reading a device can change.
template <class Reads>
void Machine::with_state_kept(const Reads& reads) {
    std::vector<uint8_t> saved;
    save_memory(saved);
    const bool irq_check = irq_check_;
    const bool outside_irq_change = outside_irq_change_;
    const Stop stop = pending;
    const uint8_t reset_request = reset_request_;
    reads();
    load_memory(saved);
    irq_check_ = irq_check;
    outside_irq_change_ = outside_irq_change;
    pending = stop;
    reset_request_ = reset_request;
}

uint32_t Machine::peek_register(common::MmioDevice& device, uint32_t offset, unsigned size) {
    uint32_t value = 0;
    with_state_kept([&] { value = MappedDevice(*this, device, 0, 0).peek(offset, size); });
    return value;
}

bool Machine::peek(uint32_t address, std::span<uint8_t> bytes) {
    if (!mem.mapped(address, uint32_t(bytes.size()))) {
        return false;
    }
    std::vector<size_t> of_devices;
    for (size_t i = 0; i < bytes.size(); i++) {
        const uint32_t at = address + uint32_t(i);
        if (const uint8_t* const direct = mem.direct_read_byte(at)) {
            bytes[i] = *direct;
        } else if (mem.device_at(at) != nullptr) {
            of_devices.push_back(i);
        } else {
            bytes[i] = uint8_t(mem.read(at, 1));
        }
    }
    if (!of_devices.empty()) {
        with_state_kept([&] {
            for (const size_t i : of_devices) {
                const uint32_t at = address + uint32_t(i);
                auto& device = dynamic_cast<MappedDevice&>(*mem.device_at(at));
                bytes[i] = uint8_t(device.peek(at - device.base(), 1));
            }
        });
    }
    return true;
}

bool Machine::peek(uint32_t address, uint8_t& value) {
    return peek(address, {&value, 1});
}

bool Machine::poke(uint32_t address, uint8_t value) {
    if (mem.reach(address, 1, true) != MemoryMap::Reach::Plain) {
        return false;
    }
    mem.write(address, 1, value);
    return true;
}

}  // namespace sim::mcore
