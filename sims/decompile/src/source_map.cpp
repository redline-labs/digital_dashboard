#include "source_map.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include "architecture.hh"
#include "fspec.hh"
#include "translate.hh"

namespace sim::decompile {

// ---------------------------------------------------------------------------------- the text's lines

void LineRecorder::tagLine() {
    line_++;
    EmitNoMarkup::tagLine();
}
void LineRecorder::tagLine(ghidra::int4 indent) {
    line_++;
    EmitNoMarkup::tagLine(indent);
}
void LineRecorder::tagVariable(const std::string& name, syntax_highlight color, const ghidra::Varnode* v,
                               const ghidra::PcodeOp* op) {
    add(op);
    EmitNoMarkup::tagVariable(name, color, v, op);
}
void LineRecorder::tagOp(const std::string& name, syntax_highlight color, const ghidra::PcodeOp* op) {
    // "while (true)" has a condition's operation, which is only tested further down
    if (name != "if" && name != "while" && name != "for") {
        add(op);
    }
    EmitNoMarkup::tagOp(name, color, op);
}
void LineRecorder::tagFuncName(const std::string& name, syntax_highlight color, const ghidra::Funcdata* f,
                               const ghidra::PcodeOp* op) {
    add(op);
    EmitNoMarkup::tagFuncName(name, color, f, op);
}
void LineRecorder::tagField(const std::string& name, syntax_highlight color, const ghidra::Datatype* type, ghidra::int4 offset,
                            const ghidra::PcodeOp* op) {
    add(op);
    EmitNoMarkup::tagField(name, color, type, offset, op);
}

namespace {

uint32_t address_of(const ghidra::PcodeOp& op) {
    return uint32_t(op.getAddr().getOffset());
}

// The operation whose statement `op` is printed in; none if that is not clear.
const ghidra::PcodeOp* statement_of(const ghidra::PcodeOp* op) {
    for (;;) {
        const ghidra::Varnode* const out = op->getOut();
        if (out == nullptr || !out->isImplied()) {
            return op;
        }
        op = out->loneDescend();
        if (op == nullptr || op->isMarker()) {
            return nullptr;
        }
    }
}

// The code as a graph: where each instruction can go.
using Ways = std::map<uint32_t, std::vector<uint32_t>>;
Ways ways_through(ghidra::Funcdata& f, const Code& code) {
    Ways out;
    for (const auto& [at, instruction] : code) {
        std::vector<uint32_t>& to = out[at];
        const auto add = [&](uint32_t address) {
            if (code.contains(address) && std::ranges::find(to, address) == to.end()) {
                to.push_back(address);
            }
        };
        if (instruction.goes_on) {
            add(at + instruction.length);
        }
        std::ranges::for_each(instruction.jumps, add);
    }
    for (int k = 0; k < f.numJumpTables(); k++) {
        const ghidra::JumpTable& table = *f.getJumpTable(k);
        const auto from = out.find(uint32_t(table.getOpAddress().getOffset()));
        for (int n = 0; from != out.end() && n < table.numEntries(); n++) {
            const auto to = uint32_t(table.getAddressByIndex(n).getOffset());
            if (code.contains(to) && std::ranges::find(from->second, to) == from->second.end()) {
                from->second.push_back(to);
            }
        }
    }
    return out;
}

// What is known before each instruction, followed through the code. `after`(address, known) is what is known behind it;
// where ways meet, `join` makes one of two.
template <class Known, class After, class Join>
std::map<uint32_t, Known> follow(const Ways& ways, uint32_t entry, Known at_entry, After&& after, Join&& join) {
    if (!ways.contains(entry)) {  // there is no code
        return {};
    }
    std::map<uint32_t, Known> known{{entry, at_entry}};
    std::set<uint32_t> work{entry};
    while (!work.empty()) {
        const uint32_t at = *work.begin();
        work.erase(work.begin());
        const Known behind = after(at, known.at(at));
        for (const uint32_t to : ways.at(at)) {
            const auto [it, first] = known.try_emplace(to, behind);
            const Known now = first ? behind : join(it->second, behind);
            if (first || now != it->second) {
                it->second = now;
                work.insert(to);
            }
        }
    }
    return known;
}

void add_to(std::vector<Range>& ranges, uint32_t at, uint32_t length) {
    if (!ranges.empty() && ranges.back().last + 1 == at) {
        ranges.back().last = at + length - 1;
    } else {
        ranges.push_back({at, at + length - 1});
    }
}

// Which byte of a variable, counted from the low one, each byte of the registers holds.
using Held = std::map<uint32_t, uint32_t>;

class Finder {
   public:
    Finder(ghidra::Funcdata& f, const Code& code)
        : spaces_(*f.getArch()), translate_(*f.getArch()->translate), registers_(f.getArch()->getSpaceByName("register")), code_(code) {
        for (int k = 0; k < f.numCalls(); k++) {
            calls_[address_of(*f.getCallSpecs(k)->getOp())] = f.getCallSpecs(k);
        }
    }

    // The registers that have a value once it is there; none if that is not clear.
    Held after(const ghidra::Varnode& v) const {
        Held out;
        const auto size = uint32_t(v.getSize());
        const auto offset = v.getOffset();
        if (v.getSpace() == registers_) {
            const bool taken_apart = v.isWritten() && v.getDef()->code() == ghidra::CPUI_SUBPIECE;
            if (taken_apart && changes(address_of(*v.getDef()), bytes_of(uint32_t(offset), size))) {
                return {};  // it was there before the instruction, which may be what changes it
            }
            for (uint32_t k = 0; k < size; k++) {
                out[uint32_t(offset) + k] = part_of(k, size);
            }
        } else if (v.getSpace()->getType() == ghidra::IPTR_JOIN) {
            const ghidra::JoinRecord* const pieces = joined(offset);
            for (uint32_t k = 0; pieces != nullptr && k < size; k++) {
                int piece = 0;
                const ghidra::Address byte = pieces->getEquivalentAddress(offset + k, piece);
                if (byte.isInvalid() || byte.getSpace() != registers_) {
                    return {};
                }
                out[uint32_t(byte.getOffset())] = part_of(k, size);
            }
        } else if (v.getSpace()->getType() == ghidra::IPTR_INTERNAL && v.isWritten()) {
            const ghidra::PcodeOp& op = *v.getDef();
            if (op.code() == ghidra::CPUI_PIECE) {
                return pieced(op);
            }
            const auto instruction = code_.find(address_of(op));
            if (instruction == code_.end()) {
                return {};
            }
            for (uint32_t k = 0; k < size; k++) {
                const auto from = instruction->second.temporaries.find(uint32_t(offset) + k);
                if (from == instruction->second.temporaries.end()) {
                    return {};  // the decompiler's own
                }
                for (const auto& [byte, origin] : instruction->second.after) {
                    if (origin == from->second) {
                        out[byte] = part_of(k, size);
                    }
                }
            }
        }
        return out;
    }

    // What they hold after an instruction that does not give the variable another value.
    Held moved(uint32_t at, const Held& before) const {
        const Fetched& instruction = code_.at(at);
        const auto call = calls_.find(at);
        Held out;
        for (const auto& [byte, part] : before) {
            const bool lost = instruction.calls &&
                              (call == calls_.end() ||
                               call->second->hasEffect({registers_, byte}, 1) != ghidra::EffectRecord::unaffected);
            if (!lost && !instruction.after.contains(byte)) {
                out[byte] = part;
            }
        }
        for (const auto& [byte, origin] : instruction.after) {
            if (const auto it = before.find(origin.offset);
                !instruction.calls && origin.kind == Fetched::Origin::Kind::Before && it != before.end()) {
                out[byte] = it->second;
            }
        }
        return out;
    }

    // All `size` bytes of it, in registers of one size, the low part first
    std::vector<std::string> registers(const Held& held, uint32_t size, uint32_t widest) const {
        for (uint32_t each = std::min(size, widest); each > 0; each /= 2) {
            std::vector<std::string> out;
            for (uint32_t part = 0; part < size; part += each) {
                for (const auto& [byte, holds] : held) {
                    bool all = holds == part + part_of(0, each);
                    for (uint32_t k = 1; all && k < each; k++) {
                        const auto next = held.find(byte + k);
                        all = next != held.end() && next->second == part + part_of(k, each);
                    }
                    if (const std::string name = all ? name_of(byte, each) : ""; !name.empty()) {
                        out.push_back(name);
                        break;
                    }
                }
            }
            if (out.size() * each == size) {
                return out;
            }
        }
        return {};
    }

   private:
    // Which byte the k-th of so many is, by its address, counted from the low one
    uint32_t part_of(uint32_t k, uint32_t size) const { return registers_->isBigEndian() ? size - 1 - k : k; }
    static Fetched::Bytes bytes_of(uint32_t offset, uint32_t size) { return {offset, offset + size - 1}; }
    bool changes(uint32_t at, const Fetched::Bytes& bytes) const {
        const auto it = code_.find(at);
        return it == code_.end() || it->second.calls ||
               std::ranges::any_of(it->second.registers, [&](const Fetched::Bytes& r) { return r.overlaps(bytes); });
    }

    // The pieces of a place in several registers. It may be only a part of them, and Ghidra finds them by the start.
    const ghidra::JoinRecord* joined(ghidra::uintb offset) const {
        for (ghidra::uintb back = 0; back <= std::min<ghidra::uintb>(offset, 7); back++) {
            try {
                const ghidra::JoinRecord* const pieces = spaces_.findJoin(offset - back);
                return back < pieces->getUnified().size ? pieces : nullptr;
            } catch (const ghidra::LowlevelError&) {
            }
        }
        return nullptr;
    }

    // Two values side by side: each where it was put, if that is still so at the second.
    Held pieced(const ghidra::PcodeOp& op) const {
        Held out;
        const uint32_t to = address_of(op);
        uint32_t part = 0;
        for (const int slot : {1, 0}) {  // the low one
            const ghidra::Varnode& v = *op.getIn(slot);
            if (!v.isWritten() || v.getDef()->isMarker() || v.getDef()->getParent() != op.getParent()) {
                return {};
            }
            Held piece = after(v);
            for (auto it = code_.upper_bound(address_of(*v.getDef())); it != code_.end() && it->first <= to; ++it) {
                piece = moved(it->first, piece);
            }
            for (const auto& [byte, holds] : piece) {
                out[byte] = part + holds;
            }
            part += uint32_t(v.getSize());
        }
        return out;
    }

    // A register that has these bytes as its low ones: some have no name for a half.
    std::string name_of(uint32_t offset, uint32_t size) const {
        std::string name = translate_.getRegisterName(registers_, offset, int(size));
        if (name.empty()) {
            return "";
        }
        const ghidra::VarnodeData& r = translate_.getRegister(name);
        const bool low = registers_->isBigEndian() ? r.offset + r.size == offset + size : r.offset == offset;
        return low ? name : "";
    }

    const ghidra::AddrSpaceManager& spaces_;
    const ghidra::Translate& translate_;
    ghidra::AddrSpace* const registers_;
    const Code& code_;
    std::map<uint32_t, const ghidra::FuncCallSpecs*> calls_;
};

// The instruction that completes what an operation says. A value for a variable in memory is, to the decompiler, there
// as soon as it is worked out; the instruction that writes it comes later.
uint32_t completed_at(const ghidra::PcodeOp& op, const Code& code) {
    const uint32_t at = address_of(op);
    const ghidra::Varnode* const out = op.getOut();
    if (out == nullptr || out->isImplied() || op.isCall() || !code.contains(at)) {
        return at;
    }
    const ghidra::AddrSpace* const memory = op.getAddr().getSpace();
    const ghidra::HighVariable& variable = *out->getHigh();
    for (int k = 0; k < variable.numInstances(); k++) {
        const ghidra::Varnode& v = *variable.getInstance(k);
        if (v.getSpace() != memory) {
            continue;
        }
        const auto writes = [&v](const Fetched::Access& a) {
            return a.kind == Reference::Kind::Write && a.to < v.getOffset() + ghidra::uintb(v.getSize()) &&
                   v.getOffset() < a.to + a.size;
        };
        for (auto it = code.find(at); it != code.end(); ++it) {
            if (std::ranges::any_of(it->second.accesses, writes)) {
                return it->first;
            }
            if (it->second.calls || !it->second.jumps.empty() || !it->second.goes_on) {
                break;
            }
        }
        break;
    }
    return at;
}

}  // namespace

std::vector<Statement> statements(ghidra::Funcdata& f, const Code& code, const std::vector<LineRecorder::Token>& tokens) {
    std::map<uint32_t, uint32_t> line_at;  // of the instruction that completes a statement
    std::map<const ghidra::PcodeOp*, uint32_t> line_of;
    for (const LineRecorder::Token& token : tokens) {
        if (const ghidra::PcodeOp* const op = statement_of(token.op); op != nullptr) {
            line_of.try_emplace(op, token.line);  // a long one goes over several lines
        }
    }
    // An instruction does what is written first. A return is only said to be one if it does nothing else, and one
    // return for many is the last. (Not by their order here, which is where the operations are in memory.)
    std::map<uint32_t, uint32_t> returns_at;
    for (const auto& [op, line] : line_of) {
        const uint32_t at = completed_at(*op, code);
        if (op->code() == ghidra::CPUI_RETURN) {
            const auto it = returns_at.try_emplace(at, line).first;
            it->second = std::max(it->second, line);
        } else {
            const auto it = line_at.try_emplace(at, line).first;
            it->second = std::min(it->second, line);
        }
    }
    line_at.insert(returns_at.begin(), returns_at.end());

    const Ways ways = ways_through(f, code);
    std::map<uint32_t, std::vector<uint32_t>> from;
    for (const auto& [at, all] : ways) {
        for (const uint32_t to : all) {
            from[to].push_back(at);
        }
    }
    // Nothing in the text is the check before a jump by a table that the value is in it: it is the switch's.
    const auto only_way_to = [&](uint32_t at) -> std::optional<uint32_t> {
        const auto it = from.find(at);
        const bool one = it != from.end() && it->second.size() == 1 && ways.at(it->second.front()).size() == 1;
        return one ? std::optional(it->second.front()) : std::nullopt;
    };
    for (int k = 0; k < f.numJumpTables(); k++) {
        const auto jump = uint32_t(f.getJumpTable(k)->getOpAddress().getOffset());
        const auto line = line_at.find(jump);
        if (line == line_at.end()) {
            continue;
        }
        uint32_t begin = jump;
        while (const auto before = only_way_to(begin)) {
            begin = *before;
        }
        const auto sources = from.find(begin);
        if (sources == from.end() || sources->second.size() != 1) {
            continue;
        }
        const uint32_t check = sources->second.front();
        bool said = line_at.contains(check);
        for (auto at = only_way_to(check); at && !said; at = only_way_to(*at)) {
            said = line_at.contains(*at);
        }
        if (!said) {
            line_at.emplace(check, line->second);
        }
    }
    // An instruction belongs to the statement that is completed next, unless something else can come in between.
    std::vector<Statement> out;
    std::optional<uint32_t> begun;  // of the current block, what no statement has yet
    std::optional<uint32_t> previous;
    std::map<uint32_t, size_t> last_of;  // of a block, by its last instruction: its last statement
    std::optional<size_t> last;
    const auto end_block = [&] {
        if (!previous) {
            return;
        }
        if (last) {
            if (begun) {  // the jump behind it
                out[*last].code.last = *previous + code.at(*previous).length - 1;
            }
            last_of[*previous] = *last;
        }
        begun.reset();
        last.reset();
    };
    std::vector<size_t> leading;  // the first of each block
    for (const auto& [at, instruction] : code) {
        const auto sources = from.find(at);
        const bool joined = previous && ways.at(*previous) == std::vector{at} && sources != from.end() &&
                            sources->second == std::vector{*previous};
        if (!joined) {
            end_block();
        }
        if (!begun) {
            begun = at;
        }
        if (const auto line = line_at.find(at); line != line_at.end()) {
            const uint32_t end = at + instruction.length - 1;
            if (last && out[*last].line == line->second) {
                out[*last].code.last = end;
            } else {
                if (!last) {
                    leading.push_back(out.size());
                }
                out.push_back({line->second, {*begun, end}, true});
                last = out.size() - 1;
            }
            begun.reset();
        }
        previous = at;
    }
    end_block();
    // "a && b" and "for (a; b; c)" are one line in several blocks: it starts where something else comes from.
    for (const size_t k : leading) {
        const auto sources = from.find(out[k].code.first);
        if (sources == from.end() || out[k].code.first == uint32_t(f.getAddress().getOffset())) {
            continue;
        }
        out[k].start = !std::ranges::all_of(sources->second, [&](uint32_t source) {
            const auto it = last_of.find(source);
            return it != last_of.end() && out[it->second].line == out[k].line;
        });
    }
    return out;
}

// ---------------------------------------------------------------------------------- where variables are

namespace {
// What the variables of one function have in common.
struct Around {
    const Code& code;
    const Language& language;
    uint32_t entry;
    Ways ways;
    Finder finder;
    std::map<uint32_t, std::optional<int32_t>> moved;  // before an instruction: the stack pointer, from the start
    std::map<const ghidra::Symbol*, std::vector<const ghidra::Varnode*>> values;

    Around(ghidra::Funcdata& f, const Code& all, const Language& l)
        : code(all), language(l), entry(uint32_t(f.getAddress().getOffset())), ways(ways_through(f, all)),
          finder(f, all) {
        moved = follow(
            ways, entry, std::optional<int32_t>(0),
            [&](uint32_t at, std::optional<int32_t> by) {
                const auto more = code.at(at).moves_stack;
                return by && more ? std::optional(*by + *more) : std::nullopt;
            },
            [](std::optional<int32_t> a, std::optional<int32_t> b) { return a == b ? a : std::nullopt; });
        for (auto it = f.beginLoc(); it != f.endLoc(); ++it) {
            const ghidra::Varnode* const v = *it;
            if (!v->isFree() && !v->isAnnotation() && !v->isConstant() && v->getHigh()->getSymbol() != nullptr) {
                values[v->getHigh()->getSymbol()].push_back(v);
            }
        }
    }
};

std::vector<Holder> holders_of(const ghidra::Symbol& variable, const Around& around) {
    std::vector<Holder> out;
    const auto& [code, language, entry, ways, finder, moved, values] = around;

    // A place in the stack: that far from where the stack pointer was at the start.
    const ghidra::SymbolEntry* const first = variable.numEntries() > 0 ? variable.getMapEntry(0) : nullptr;
    const auto* const mapped = first != nullptr && !first->isDynamic() && !first->isConflict()
                                   ? static_cast<const ghidra::MapEntry*>(first) : nullptr;
    if (mapped != nullptr && mapped->getAddr().getSpace()->getType() == ghidra::IPTR_SPACEBASE) {
        std::map<int32_t, std::vector<Range>> by_offset;
        for (const auto& [at, by] : moved) {
            if (by) {
                // (a near pointer's 16 bits: below the start is negative)
                add_to(by_offset[int16_t(mapped->getAddr().getOffset()) - *by], at, code.at(at).length);
            }
        }
        for (auto& [offset, ranges] : by_offset) {
            out.push_back({std::move(ranges), {}, std::string(language.stack_pointer), offset + language.stack_pointer_above});
        }
        return out;
    }

    // Registers: from where it is given a value to where it is given another one, in whichever registers still have it.
    // (The decompiler knows how long it uses a variable, which can be longer than its register keeps it, and drops the
    // copies that the code makes.)
    const auto size = uint32_t(variable.getType()->getSize());
    struct Given {
        bool changes = false;  // it has another value from here, wherever that is
        uint32_t order = 0;
        Held held;
    };
    std::map<uint32_t, Given> given;  // by an instruction
    std::map<uint32_t, Held> met;     // where ways meet, before an instruction
    Held at_entry;
    const auto its = values.find(&variable);
    const auto found = its != values.end() ? std::span(its->second) : std::span<const ghidra::Varnode* const>();
    for (const ghidra::Varnode* const value : found) {
        const ghidra::Varnode& v = *value;
        const bool whole = v.getHigh()->getSymbolOffset() <= 0 && uint32_t(v.getSize()) == size;
        const Held held = whole ? finder.after(v) : Held{};
        if (v.isInput()) {
            at_entry.insert(held.begin(), held.end());
            continue;
        }
        const ghidra::PcodeOp& op = *v.getDef();
        const uint32_t at = address_of(op);
        if (op.code() == ghidra::CPUI_MULTIEQUAL) {
            for (const auto& [byte, part] : held) {
                met[at][byte] = part;
            }
            continue;
        }
        const bool same = (op.code() == ghidra::CPUI_COPY || op.code() == ghidra::CPUI_INDIRECT) &&
                          op.getIn(0)->getHigh() == v.getHigh();
        Given& now = given[at];
        if (!same && (!now.changes || op.getSeqNum().getOrder() >= now.order)) {
            now = {true, uint32_t(op.getSeqNum().getOrder()), held};
        } else if (same && !now.changes) {
            now.held.insert(held.begin(), held.end());
        }
    }

    const auto meet = [&](uint32_t at, Held held) {
        if (const auto it = met.find(at); it != met.end()) {
            for (const auto& [byte, part] : it->second) {
                held[byte] = part;
            }
        }
        return held;
    };
    const auto held = follow(
        ways, entry, at_entry,
        [&](uint32_t at, const Held& before) {
            const Held had = meet(at, before);
            Held out_of = finder.moved(at, had);
            if (const auto it = given.find(at); it != given.end()) {
                if (it->second.changes) {
                    out_of.clear();
                }
                for (const auto& [byte, part] : it->second.held) {
                    out_of[byte] = part;
                }
            }
            return out_of;
        },
        [](const Held& a, const Held& b) {
            Held both;
            std::ranges::set_intersection(a, b, std::inserter(both, both.end()));
            return both;
        });
    std::map<std::vector<std::string>, std::vector<Range>> by_registers;
    for (const auto& [at, before] : held) {
        if (std::vector<std::string> names = finder.registers(meet(at, before), size, language.register_size); !names.empty()) {
            add_to(by_registers[std::move(names)], at, code.at(at).length);
        }
    }
    for (auto& [names, ranges] : by_registers) {
        out.push_back({std::move(ranges), names, "", 0});
    }
    return out;
}
}  // namespace

std::vector<std::vector<Holder>> holders(ghidra::Funcdata& f, const Code& code,
                                         std::span<const ghidra::Symbol* const> variables, const Language& language) {
    const Around around(f, code, language);
    std::vector<std::vector<Holder>> out;
    for (const ghidra::Symbol* const variable : variables) {
        out.push_back(holders_of(*variable, around));
    }
    return out;
}

}  // namespace sim::decompile
