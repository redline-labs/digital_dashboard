#include <algorithm>
#include <bit>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "jit/translator.h"
#include "mcore/jit.h"
#include "mcore/machine.h"

namespace sim::mcore::jit {

namespace {


template <class T>
void append(std::string& out, const T& value) {
    static_assert(std::has_unique_object_representations_v<T>);
    out.append(reinterpret_cast<const char*>(&value), sizeof value);
}

// The registers an instruction may write, by bit.
uint32_t may_write(const Insn& insn) {
    const uint32_t rx = 1u << insn.x;
    if (insn.op == Op::St || insn.op == Op::Sth || insn.op == Op::Stb || insn.op == Op::Stm || insn.op == Op::Stq) {
        return 0;
    }
    if (insn.op == Op::Ldm) {
        return ~0u << insn.imm & 0xFFFFu;
    }
    if (insn.op == Op::Ldq) {
        return 0xF0;
    }
    if (insn.op == Op::Xtrb) {
        return rx | 1u << kExtractedByte;
    }
    return insn.op == Op::Jsr || insn.op == Op::Jsri || insn.op == Op::Bsr ? rx | 1u << kLinkRegister : rx;
}

bool outside(uint32_t address, uint32_t bytes, uint32_t base, uint32_t size) {
    return address - base >= size || size - (address - base) < bytes;
}

// Finds the accesses that will not be plain, from the registers as the block starts and what its moves of constants
// put there.
void mark_accesses_off_plain_memory(std::vector<SourceInstruction>& instructions, const CpuState& s,
                                    const PlainMemory& plain) {
    std::array<uint32_t, kRegisters> value = s.r;
    uint32_t known = 0xFFFF;
    for (SourceInstruction& instruction : instructions) {
        const Insn& insn = instruction.insn;
        const MemoryAccess& access = instruction.form.access;
        if (instruction.form.kind == NativeForm::Kind::Access && (known >> access.base_register & 1) != 0) {
            const uint32_t address = value[access.base_register] + access.displacement;
            const uint32_t bytes = access.word_count != 0 ? access.word_count * 4 : access.size;
            const bool in_rom = access.word_count == 0 && !outside(address, bytes, plain.rom_base, plain.rom_size);
            instruction.off_plain_memory = outside(address, bytes, plain.base, plain.size) && !in_rom;
        }
        const bool source_known = (known >> insn.y & 1) != 0;
        const uint32_t source = value[insn.y];
        known &= ~may_write(insn);
        if (instruction.form.kind == NativeForm::Kind::Literal && instruction.literal != nullptr) {
            value[insn.x] = load_be32(instruction.literal);
            known |= 1u << insn.x;
        } else if (insn.op == Op::Movi || (insn.op == Op::Mov && source_known)) {
            value[insn.x] = insn.op == Op::Movi ? insn.imm : source;
            known |= 1u << insn.x;
        }
    }
}

}  // namespace

struct JitEngine::Impl {
    Impl(Machine& m, std::unique_ptr<Translator> t) : machine(m), translator(std::move(t)), config(m.cost.cfg) {}

    // ------------------------------------------------------------------ the plain memory
    PlainMemory describe() const;
    void rebuild_pages();
    void close_pages();
    uint64_t closed_below() const;

    // ------------------------------------------------------------------ translations
    NativeBlock native_of(const Block*& block);
    std::vector<SourceInstruction> source_of(const Block& block) const;
    std::string key_of(const Block& block, const std::vector<SourceInstruction>& instructions) const;
    uint64_t required_cycles(const Block& block) const;
    bool stays_with_block_engine(const Block& block) const;
    NativeBlock take(const Block& block, NativeBlock native) const;
    bool prepare();
    void flush();
    void empty_jump_table();
    void set_jump_entry(uint32_t pc, NativeBlock native, uint64_t required_cycles);

    Machine& machine;
    std::unique_ptr<Translator> translator;
    Stats stats;

    // What the code was made for.
    CostConfig config;
    PlainMemory plain;
    bool plain_moved = true;  // the map has changed it
    bool has_plain() const { return plain.size != 0; }
    const PlainMemory* plain_or_null() const { return has_plain() ? &plain : nullptr; }

    // By page: what the map and the access rights allow, and the same less what the listeners close.
    std::vector<uint8_t> open_pages;
    std::vector<uint8_t> open_rom_pages;
    std::vector<uint8_t> pages;
    std::vector<uint8_t> rom_pages;
    uint64_t closed = 0;

    std::vector<JumpTableEntry> jump_table = std::vector<JumpTableEntry>(kJumpTableEntries);
    std::vector<uint32_t> filled_jump_entries;

    // Every translation since the last flush, by the block's start. Code depends on its key alone, so that a block
    // built again after a drop (a change of the cache's mode drops them all) takes what it had.
    struct Translation {
        std::string key;
        NativeBlock native = nullptr;
    };
    std::unordered_map<uint32_t, std::vector<Translation>> translations;

    int active_runs = 0;  // a hook can run the machine: the outer run's code is then still on the stack
    uint64_t flushes = 0;
};

// ---------------------------------------------------------------------- the plain memory

PlainMemory JitEngine::Impl::describe() const {
    constexpr uint32_t kShift = MemoryMap::kProtectionPageBits;
    PlainMemory memory;
    MemoryMap::Region* const ram = machine.mem.largest_ram();
    if (ram == nullptr || (ram->base & ((1u << kShift) - 1)) != 0 || ram->size >> kShift == 0) {
        return memory;
    }
    static_assert(sizeof machine.irq_check_ == 1);
    memory.bytes = ram->bytes.data();
    memory.base = ram->base;
    memory.size = ram->size >> kShift << kShift;
    memory.page_shift = kShift;
    memory.store_barrier = reinterpret_cast<const uint8_t*>(&machine.irq_check_);
    if (MemoryMap::Region* const flash = machine.mem.rom_at(0)) {
        memory.rom_bytes = flash->bytes.data();
        memory.rom_base = flash->base;
        memory.rom_size = flash->size >> kShift << kShift;
    }
    return memory;
}

// A page is plain where the access rights let an access through and it reaches the memory's own bytes.
void JitEngine::Impl::rebuild_pages() {
    PlainMemory now = describe();
    now.pages = plain.pages;
    now.rom_pages = plain.rom_pages;
    if (now != plain) {
        plain_moved = true;
        return;
    }
    const auto allowed = [this](uint32_t address, const uint8_t* bytes, bool stores) {
        const uint8_t page = machine.pages_[address >> Machine::kPageShift];
        const bool load = (page & access::kRead) != 0 && machine.mem.direct_read_byte(address) == bytes;
        const bool store = stores && (page & access::kWrite) != 0 && machine.mem.direct_write_byte(address) == bytes;
        return uint8_t((load ? kPlainLoad : 0) | (store ? kPlainStore : 0));
    };
    for (size_t i = 0; i < open_pages.size(); i++) {
        const auto offset = uint32_t(i << plain.page_shift);
        open_pages[i] = allowed(plain.base + offset, plain.bytes + offset, true);
    }
    for (size_t i = 0; i < open_rom_pages.size(); i++) {
        const auto offset = uint32_t(i << plain.page_shift);
        open_rom_pages[i] = allowed(plain.rom_base + offset, plain.rom_bytes + offset, false);
    }
    close_pages();
}

uint64_t JitEngine::Impl::closed_below() const {
    return machine.on_read || machine.on_write ? uint64_t{1} << 32 : machine.snoop_below_;
}

void JitEngine::Impl::close_pages() {
    closed = closed_below();
    const auto close = [this](const std::vector<uint8_t>& open, std::vector<uint8_t>& out, uint32_t base) {
        const uint64_t bytes = closed > base ? closed - base : 0;
        const auto count = std::ptrdiff_t(
            std::min<uint64_t>(open.size(), (bytes + (1u << plain.page_shift) - 1) >> plain.page_shift));
        std::fill_n(out.begin(), count, uint8_t{0});
        std::copy(open.begin() + count, open.end(), out.begin() + count);
    };
    close(open_pages, pages, plain.base);
    close(open_rom_pages, rom_pages, plain.rom_base);
}

// ---------------------------------------------------------------------- translations

std::vector<SourceInstruction> JitEngine::Impl::source_of(const Block& block) const {
    const std::vector<uint8_t>& code = machine.code_;
    std::vector<SourceInstruction> instructions;
    instructions.reserve(block.count);
    for (uint32_t i = 0; i < block.count; i++) {
        SourceInstruction instruction{.insn = block.insns[i],
                                      .form = native_form(block.insns[i], block.start_pc + i * kInstructionSize)};
        const NativeForm::Kind kind = instruction.form.kind;
        const uint32_t target = instruction.form.target;
        if ((kind == NativeForm::Kind::Literal || kind == NativeForm::Kind::JumpLiteral) &&
            uint64_t{target} + 4 <= code.size()) {
            instruction.literal = &code[target];
        }
        instructions.push_back(std::move(instruction));
    }
    if (has_plain()) {
        mark_accesses_off_plain_memory(instructions, machine.cpu, plain);
    }
    return instructions;
}

// All that a translation is made from, but for `config` and `plain`, whose change flushes. The cost model looks at the
// words before the block and after it too.
std::string JitEngine::Impl::key_of(const Block& block, const std::vector<SourceInstruction>& instructions) const {
    const CacheMode mode = machine.cost.mode();
    const auto word_at = [this](uint32_t pc) {
        return uint64_t{pc} + 2 <= machine.code_.size() ? load_be16(&machine.code_[pc]) : uint16_t{0};
    };
    std::string key;
    append(key, std::bit_cast<std::array<uint8_t, sizeof mode>>(mode));
    append(key, word_at(block.start_pc - kInstructionSize));
    append(key, word_at(block.end_pc()));
    for (const SourceInstruction& instruction : instructions) {
        append(key, std::bit_cast<uint64_t>(instruction.insn));
        append(key, reinterpret_cast<uintptr_t>(instruction.literal));
        key.push_back(instruction.off_plain_memory ? 1 : 0);
    }
    return key;
}

// The most that all but the last can take, and the last one's first cycle.
uint64_t JitEngine::Impl::required_cycles(const Block& block) const {
    uint64_t cycles = 1;
    for (uint32_t i = 0; i + 1 < block.count; i++) {
        const uint32_t pc = block.start_pc + i * kInstructionSize;
        const bool enters_line = i == 0 || (pc & (cache::kLineBytes - 1)) == 0;
        cycles += machine.cost.bound(block.insns[i], pc, enters_line, true);
    }
    return cycles;
}

bool JitEngine::Impl::stays_with_block_engine(const Block& block) const {
    const Insn& load = block.insns[0];
    const bool polls_device =
        block.poll_loop != 0 && machine.mem.device_at(machine.cpu.r[load.y] + load.imm) != nullptr;
    return polls_device || machine.pc_watched(block.start_pc) || !Translator::translatable(machine.cost);
}

NativeBlock JitEngine::Impl::take(const Block& block, NativeBlock native) const {
    block.native.entry = reinterpret_cast<void (*)()>(native);
    block.native.required_cycles = required_cycles(block);
    return native;
}

// Null: the block engine runs it. A flush takes the block away and builds it again, and it can be null then.
NativeBlock JitEngine::Impl::native_of(const Block*& block) {
    Block::Native& state = block->native;
    if (state.entry != nullptr) [[likely]] {
        return reinterpret_cast<NativeBlock>(state.entry);
    }
    const uint8_t threshold = machine.cfg.jit_threshold;
    const auto earlier = translations.find(block->start_pc);
    if (state.declined || (state.visits < threshold && (state.visits != 0 || earlier == translations.end()))) {
        state.visits = uint8_t(std::min(state.visits + 1, 255));
        return nullptr;
    }
    if (stays_with_block_engine(*block)) {
        state.declined = true;
        stats.declined++;
        return nullptr;
    }

    std::vector<SourceInstruction> instructions = source_of(*block);
    std::string key = key_of(*block, instructions);
    if (earlier != translations.end()) {
        const auto same = std::ranges::find(earlier->second, key, &Translation::key);
        if (same != earlier->second.end()) {
            stats.reused++;
            return take(*block, same->native);
        }
    }
    if (state.visits < threshold) {
        state.visits++;
        return nullptr;
    }

    const auto translate = [&] {
        return translator->translate({.start_pc = block->start_pc,
                                      .instructions = instructions,
                                      .plain_memory = plain_or_null(),
                                      .cost_model = &machine.cost});
    };
    try {
        std::expected<NativeBlock, AllocationError> native = translate();
        if (!native && active_runs == 1) {
            const uint32_t pc = block->start_pc;
            flush();
            stats.flushes++;
            block = find_or_build_block(machine, pc);
            if (block == nullptr) {
                return nullptr;
            }
            instructions = source_of(*block);
            key = key_of(*block, instructions);
            native = translate();
        }
        if (native) {
            stats.blocks++;
            translations[block->start_pc].push_back({.key = std::move(key), .native = *native});
            return take(*block, *native);
        }
    } catch (const JitError& error) {
        SPDLOG_WARN("mcore: the block at 0x{:06x} stays with the block engine: {}", block->start_pc, error.what());
    }
    block->native.declined = true;
    stats.declined++;
    return nullptr;
}

void JitEngine::Impl::empty_jump_table() {
    for (const uint32_t index : filled_jump_entries) {
        jump_table[index] = {};
    }
    filled_jump_entries.clear();
}

void JitEngine::Impl::set_jump_entry(uint32_t pc, NativeBlock native, uint64_t required_cycles) {
    const uint32_t index = jump_table_index(pc);
    JumpTableEntry& entry = jump_table[index];
    if ((entry.pc & 1) != 0) {
        filled_jump_entries.push_back(index);
    }
    entry = {.pc = pc, .entry = translator->chain_entry(native), .required_cycles = required_cycles};
}

void JitEngine::Impl::flush() {
    machine.blocks_.drop_all();
    empty_jump_table();  // (there may have been no block to drop)
    translations.clear();
    translator->reset();
    flushes++;
}

// What has changed between two runs. False: native code of an outer run is for what was.
bool JitEngine::Impl::prepare() {
    if (plain_moved || config != machine.cost.cfg) [[unlikely]] {
        if (active_runs != 1) {
            return false;
        }
        flush();
        config = machine.cost.cfg;
        plain = describe();
        open_pages.assign(plain.size >> MemoryMap::kProtectionPageBits, 0);
        open_rom_pages.assign(plain.rom_size >> MemoryMap::kProtectionPageBits, 0);
        pages = open_pages;
        rom_pages = open_rom_pages;
        plain.pages = pages.data();
        plain.rom_pages = rom_pages.data();
        plain_moved = false;
        rebuild_pages();
    }
    if (closed != closed_below()) {
        close_pages();
    }
    return true;
}

// ---------------------------------------------------------------------- the run

// One that C++ runs for a block, as the block engine does. The block is left after it if it may not be what comes next
// any more, or a break is to be taken before the next instruction.
template <Op kOp>
uint32_t JitEngine::run_instruction(BlockContext* context, uint64_t insn_bits, uint32_t pc) {
    Machine& machine = *context->machine;
    Insn insn = std::bit_cast<Insn>(insn_bits);
    insn.op = kOp;  // (which it is: the compiler does not know)
    uint32_t next = pc;
    const Flow flow = execute_insn<false>(*context->state, machine, insn, next, context->stop);
    context->next_pc = next;
    switch (flow) {
        case Flow::Next:
        case Flow::NextAfterAccess: {
            const bool leave = machine.break_requested_ || machine.blocks_.dropped();
            return uint32_t(leave ? Outcome::Jumped : Outcome::Continue);
        }
        case Flow::Jumped: return uint32_t(Outcome::Jumped);
        case Flow::Stopped: return uint32_t(Outcome::Stopped);
    }
    return uint32_t(Outcome::Stopped);
}

template <bool kObserved>
Stop JitEngine::run_loop(uint64_t limit) {
    Impl& e = *impl_;
    Machine& machine = e.machine;
    CpuState& s = machine.cpu;
    uint32_t pc = s.pc;
    Stop stop;

    BlockContext context{.state = &s,
                         .machine = &machine,
                         .plain_bytes = e.plain.bytes,
                         .plain_pages = e.plain.pages,
                         .plain_store_barrier = e.plain.store_barrier,
                         .plain_rom_bytes = e.plain.rom_bytes,
                         .plain_rom_pages = e.plain.rom_pages,
                         .limit = limit,
                         .jump_table = e.jump_table.data(),
                         .cost_state = &machine.cost.state};
    // The link of the exit that came back to here, filled once its target has code. A flush takes it away.
    ChainLink* link = nullptr;
    uint64_t link_flushes = 0;

    for (;;) {
        NativeBlock native = nullptr;
        uint64_t required = 0;
        const Block* block = nullptr;
        // (the jump table is small and has nearly every block that runs)
        const JumpTableEntry& known = e.jump_table[jump_table_index(pc)];
        if (known.pc == pc && !machine.break_requested_) [[likely]] {
            native = e.translator->block_of_chain_entry(known.entry);
            required = known.required_cycles;
        } else {
            block = find_or_build_block(machine, pc);
            if (block != nullptr && !machine.break_requested_) {
                native = e.native_of(block);
                required = block != nullptr ? block->native.required_cycles : 0;
            }
            if (native != nullptr) {
                e.set_jump_entry(pc, native, required);
            }
        }

        if (native == nullptr || s.cycles + required > limit) {
            link = nullptr;
            if (block == nullptr) {
                block = find_or_build_block(machine, pc);
            }
            Flow flow = Flow::Jumped;
            if (block == nullptr) {
                uint32_t next = pc;
                flow = run_undecoded<kObserved>(s, machine, next, limit, stop);
                pc = next;
            } else {
                flow = run_block<kObserved>(s, machine, *block, pc, limit, stop);
            }
            if (flow == Flow::Stopped) {
                return stop;
            }
            continue;
        }

        if (link != nullptr && link_flushes == e.flushes) {
            e.translator->fill_link(*link, native, required);
        }
        machine.blocks_.clear_dropped();
        context.unfilled_link = nullptr;
        e.stats.entries++;
        if (e.translator->run(native, &context) == uint32_t(Outcome::Stopped)) {
            return context.stop;
        }
        pc = context.next_pc;
        link = context.unfilled_link;
        link_flushes = e.flushes;
    }
}

Stop JitEngine::run(uint64_t limit) {
    Impl& e = *impl_;
    Machine& machine = e.machine;
    struct Active {
        explicit Active(int& count) : count_(count) { count_++; }
        ~Active() { count_--; }
        Active(const Active&) = delete;
        Active& operator=(const Active&) = delete;
        int& count_;
    };
    const Active active(e.active_runs);
    const bool observed = machine.observed();
    if (!e.prepare()) {
        return observed ? run_blocks<true>(machine.cpu, machine, machine.cpu.pc, limit)
                        : run_blocks<false>(machine.cpu, machine, machine.cpu.pc, limit);
    }
    return observed ? run_loop<true>(limit) : run_loop<false>(limit);
}

// ---------------------------------------------------------------------- the engine

std::unique_ptr<JitEngine> JitEngine::make(Machine& machine) {
    static constexpr InstructionHelpers kHelpers = []<size_t... kOps>(std::index_sequence<kOps...>) {
        return InstructionHelpers{&run_instruction<Op(kOps)>...};
    }(std::make_index_sequence<size_t(Op::Count_)>{});
    try {
        if (std::unique_ptr<Translator> translator = Translator::make(machine.cfg.jit_code_bytes, kHelpers)) {
            return std::unique_ptr<JitEngine>(new JitEngine(std::make_unique<Impl>(machine, std::move(translator))));
        }
        SPDLOG_WARN("mcore: no JIT for this host, the block engine runs instead");
    } catch (const JitError& error) {
        SPDLOG_WARN("mcore: no JIT, the block engine runs instead: {}", error.what());
    }
    return nullptr;
}

JitEngine::JitEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
JitEngine::~JitEngine() = default;

Stats JitEngine::stats() const {
    Stats stats = impl_->stats;
    stats.native_instructions = impl_->translator->totals().native_instructions;
    stats.helper_instructions = impl_->translator->totals().helper_instructions;
    stats.code_bytes = impl_->translator->code_bytes();
    return stats;
}

void JitEngine::pages_changed() {
    if (!impl_->plain_moved) {
        impl_->rebuild_pages();
    }
}

void JitEngine::listeners_changed() {
    if (!impl_->plain_moved && impl_->closed != impl_->closed_below()) {
        impl_->close_pages();
    }
}

void JitEngine::on_drop() {
    impl_->translator->unfill_links();
    impl_->empty_jump_table();
}

}  // namespace sim::mcore::jit
