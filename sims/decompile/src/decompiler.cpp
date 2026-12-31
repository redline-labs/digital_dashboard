#include "decompile/decompiler.h"

#include <algorithm>
#include <initializer_list>
#include <charconv>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "architecture.hh"
#include "capability.hh"
#include "comment.hh"
#include "dynamic.hh"
#include "funcdata.hh"
#include "grammar.hh"
#include "jumptable.hh"
#include "loadimage.hh"
#include "pcodeinject.hh"
#include "translate.hh"
#include "varmap.hh"

#include "fetched.h"
#include "source_map.h"

namespace sim::decompile {

namespace {

// Our numbers for P-code operations are Ghidra's.
#define SAME(ours, theirs) static_assert(int(pcode::OpCode::ours) == int(ghidra::theirs))
SAME(Copy, CPUI_COPY);
SAME(Load, CPUI_LOAD);
SAME(Store, CPUI_STORE);
SAME(Branch, CPUI_BRANCH);
SAME(CBranch, CPUI_CBRANCH);
SAME(Call, CPUI_CALL);
SAME(BranchInd, CPUI_BRANCHIND);
SAME(CallInd, CPUI_CALLIND);
SAME(CallOther, CPUI_CALLOTHER);
SAME(Return, CPUI_RETURN);
SAME(IntEqual, CPUI_INT_EQUAL);
SAME(IntNotEqual, CPUI_INT_NOTEQUAL);
SAME(IntLess, CPUI_INT_LESS);
SAME(IntSLess, CPUI_INT_SLESS);
SAME(IntZext, CPUI_INT_ZEXT);
SAME(IntSext, CPUI_INT_SEXT);
SAME(IntAdd, CPUI_INT_ADD);
SAME(IntSub, CPUI_INT_SUB);
SAME(IntCarry, CPUI_INT_CARRY);
SAME(IntSCarry, CPUI_INT_SCARRY);
SAME(IntSBorrow, CPUI_INT_SBORROW);
SAME(IntNegate, CPUI_INT_NEGATE);
SAME(IntXor, CPUI_INT_XOR);
SAME(IntAnd, CPUI_INT_AND);
SAME(IntOr, CPUI_INT_OR);
SAME(IntLeft, CPUI_INT_LEFT);
SAME(IntRight, CPUI_INT_RIGHT);
SAME(IntSRight, CPUI_INT_SRIGHT);
SAME(IntMult, CPUI_INT_MULT);
SAME(IntDiv, CPUI_INT_DIV);
SAME(IntSDiv, CPUI_INT_SDIV);
SAME(IntRem, CPUI_INT_REM);
SAME(IntSRem, CPUI_INT_SREM);
SAME(Piece, CPUI_PIECE);
SAME(SubPiece, CPUI_SUBPIECE);
SAME(LzCount, CPUI_LZCOUNT);
SAME(BoolNegate, CPUI_BOOL_NEGATE);
SAME(BoolXor, CPUI_BOOL_XOR);
SAME(BoolAnd, CPUI_BOOL_AND);
SAME(BoolOr, CPUI_BOOL_OR);
SAME(FloatEqual, CPUI_FLOAT_EQUAL);
SAME(FloatLess, CPUI_FLOAT_LESS);
SAME(FloatNaN, CPUI_FLOAT_NAN);
SAME(FloatAdd, CPUI_FLOAT_ADD);
SAME(FloatDiv, CPUI_FLOAT_DIV);
SAME(FloatMult, CPUI_FLOAT_MULT);
SAME(FloatSub, CPUI_FLOAT_SUB);
SAME(FloatNeg, CPUI_FLOAT_NEG);
SAME(FloatAbs, CPUI_FLOAT_ABS);
SAME(FloatSqrt, CPUI_FLOAT_SQRT);
SAME(FloatInt2Float, CPUI_FLOAT_INT2FLOAT);
SAME(FloatFloat2Float, CPUI_FLOAT_FLOAT2FLOAT);
SAME(FloatTrunc, CPUI_FLOAT_TRUNC);
SAME(FloatRound, CPUI_FLOAT_ROUND);
#undef SAME

constexpr const char* kRam = "ram";
constexpr const char* kRegister = "register";

std::string str(std::string_view s) {
    return std::string(s);
}

// ---------------------------------------------------------------------------------- the configuration
// The decompiler reads its configuration from trees of elements, which it normally parses out of XML files. These are
// built in memory from a Language.
using Attributes = std::initializer_list<std::pair<const char*, std::string>>;

ghidra::Element* child(ghidra::Element* parent, const char* name, Attributes attributes = {}) {
    auto* const e = new ghidra::Element(parent);  // the parent deletes it
    parent->addChild(e);
    e->setName(name);
    for (const auto& [key, value] : attributes) {
        e->addAttribute(key, value);
    }
    return e;
}
std::unique_ptr<ghidra::Element> root(const char* name) {
    auto e = std::make_unique<ghidra::Element>(nullptr);
    e->setName(name);
    return e;
}
void register_child(ghidra::Element* parent, std::string_view name) {
    child(parent, "register", {{"name", str(name)}});
}
void range(ghidra::Element* parent, const Range& r) {
    child(parent, "range", {{"space", kRam}, {"first", std::to_string(r.first)}, {"last", std::to_string(r.last)}});
}

std::unique_ptr<ghidra::Element> processor_spec(const Language& l) {
    auto spec = root("processor_spec");
    child(spec.get(), "programcounter", {{"register", str(l.program_counter)}});
    auto* const v = child(spec.get(), "volatile", {{"outputop", "write_volatile"}, {"inputop", "read_volatile"}});
    for (const Range& r : l.volatile_ranges) {
        range(v, r);
    }
    if (!l.segment.empty()) {
        auto* const s = child(spec.get(), "segmentop", {{"space", kRam}, {"userop", str(l.segment)}, {"farpointer", "yes"}});
        auto* const body = child(s, "pcode");  // (its body is Expansion's)
        child(body, "input", {{"name", "page"}, {"size", "2"}});
        child(body, "input", {{"name", "offset"}, {"size", "2"}});
        child(body, "output", {{"name", "address"}, {"size", "4"}});
        register_child(child(s, "constresolve"), l.near_page);
    }
    if (!l.at_entry.empty()) {
        auto* const set = child(child(spec.get(), "context_data"), "tracked_set", {{"space", kRam}});
        for (const RegisterValue& r : l.at_entry) {
            child(set, "set", {{"name", str(r.name)}, {"val", std::to_string(r.value)}});
        }
    }
    return spec;
}

void prototype_model(ghidra::Element* parent, const Language& l, const Convention& c) {
    const std::string pushed = std::to_string(c.pushed_by_call);
    auto* const convention = child(parent, "prototype", {{"name", str(c.name)}, {"extrapop", pushed}, {"stackshift", pushed}});
    const auto word = [&l](ghidra::Element* list, std::string_view name) {
        const int size = std::ranges::find(l.registers, name, &Register::name)->size;
        register_child(child(list, "pentry", {{"minsize", "1"}, {"maxsize", std::to_string(std::min(size, int(l.int_size)))}}), name);
    };
    const auto join = [&l](ghidra::Element* list, const std::string& high, const std::string& low) {
        child(child(list, "pentry", {{"minsize", std::to_string(l.int_size + 1)}, {"maxsize", std::to_string(2 * l.int_size)}}), "addr",
              {{"space", "join"}, {"piece1", high}, {"piece2", low}});
    };
    const auto pair = [&join](ghidra::Element* list, const RegisterPair& p) { join(list, str(p.high), str(p.low)); };
    // (before the others: Ghidra takes the first that will do)
    const auto of_floats = [](ghidra::Element* list, std::string_view name, const char* least, const char* most) {
        register_child(child(list, "pentry", {{"minsize", least}, {"maxsize", most}, {"metatype", "float"}}), name);
    };
    auto* const input = child(convention, "input");
    for (const std::string_view name : c.float_arguments) {
        of_floats(input, name, "1", "4");
    }
    for (const std::string_view name : c.double_arguments) {
        of_floats(input, name, "5", "8");
    }
    for (const std::string_view name : c.arguments) {
        word(input, name);
    }
    for (const RegisterPair& p : c.long_arguments) {
        pair(input, p);
    }
    std::string before = c.stack_words == 0 ? "" : str(c.arguments.back());
    for (int k = 0; k < c.stack_words; k++) {
        const std::string size = std::to_string(l.int_size);
        const std::string offset = std::to_string(c.stack_arguments + l.int_size * k);
        const std::string here = "stack:" + offset + ":" + size;
        child(child(input, "pentry", {{"minsize", "1"}, {"maxsize", size}}), "addr", {{"offset", offset}, {"space", "stack"}});
        join(input, here, before);
        before = here;
    }
    child(child(input, "pentry", {{"minsize", "1"}, {"maxsize", "500"}, {"align", std::to_string(std::min(l.data_alignment, l.int_size))}}), "addr",
          {{"offset", std::to_string(c.stack_arguments + l.int_size * c.stack_words)}, {"space", "stack"}});
    auto* const output = child(convention, "output");
    if (!c.float_result.empty()) {
        of_floats(output, c.float_result, "1", "4");
        of_floats(output, c.double_result, "5", "8");
    }
    word(output, c.result);
    if (!c.long_result.high.empty()) {
        pair(output, c.long_result);
    }
    auto* const unaffected = child(convention, "unaffected");
    for (const std::string_view name : c.preserved) {
        register_child(unaffected, name);
    }
    auto* const killed = child(convention, "killedbycall");
    for (const std::string_view name : c.clobbered) {
        register_child(killed, name);
    }
    if (c.stack_arguments == c.pushed_by_call + 1) {
        // (the stack pointer is at a free byte; without this a function's own is what is below the stack pointer, and what
        // is at it an argument)
        auto* const own = child(convention, "localrange");
        child(own, "range", {{"space", "stack"}, {"first", "0"}, {"last", "0"}});
        child(own, "range", {{"space", "stack"}, {"first", "0x8000"}, {"last", "0xffff"}});
    }
}

std::unique_ptr<ghidra::Element> compiler_spec(const Language& l) {
    auto spec = root("compiler_spec");
    auto* const data = child(spec.get(), "data_organization");
    const std::array<std::pair<const char*, int>, 12> sizes{{{"absolute_max_alignment", 0},
        {"machine_alignment", l.data_alignment}, {"default_alignment", 1}, {"default_pointer_alignment", l.data_alignment},
        {"pointer_size", l.pointer_size}, {"short_size", 2},
        {"integer_size", l.int_size}, {"long_size", 4}, {"long_long_size", 8}, {"float_size", 4}, {"double_size", l.double_size},
        {"long_double_size", 8}}};
    for (const auto& [name, size] : sizes) {
        child(data, name, {{"value", std::to_string(size)}});
    }
    auto* const alignments = child(data, "size_alignment_map");
    for (const int size : {1, 2, 4, 8}) {
        child(alignments, "entry", {{"size", std::to_string(size)}, {"alignment", std::to_string(std::min(size, int(l.data_alignment)))}});
    }

    child(spec.get(), "enum", {{"size", std::to_string(l.int_size)}, {"signed", "false"}});

    child(child(spec.get(), "global"), "range", {{"space", kRam}});
    child(spec.get(), "stackpointer", {{"register", str(l.stack_pointer)}, {"space", kRam}, {"growth", "negative"}});
    if (!l.system_stack.empty()) {
        child(spec.get(), "spacebase", {{"name", "sysstack"}, {"register", str(l.system_stack)}, {"space", kRam}});
    }
    register_child(child(spec.get(), "returnaddress"), l.return_address);

    for (const Convention& c : l.conventions) {
        ghidra::Element* const parent = &c == l.conventions.data() ? child(spec.get(), "default_proto") : spec.get();
        prototype_model(parent, l, c);
    }
    return spec;
}

// ---------------------------------------------------------------------------------- the program

// Ghidra has this list set by a prototype's XML alone, which can add to it and not take back.
template <auto kMember>
struct Reach {
    friend std::vector<ghidra::EffectRecord>& effects_of(ghidra::FuncProto& prototype) { return prototype.*kMember; }
};
template struct Reach<&ghidra::FuncProto::effectlist>;
std::vector<ghidra::EffectRecord>& effects_of(ghidra::FuncProto& prototype);
template <auto kMember>
struct ReachModel {
    friend std::vector<ghidra::EffectRecord>& effects_of(ghidra::ProtoModel& model) { return model.*kMember; }
};
template struct ReachModel<&ghidra::ProtoModel::effectlist>;
std::vector<ghidra::EffectRecord>& effects_of(ghidra::ProtoModel& model);

// A register pair and its low byte are at one address. Ghidra looks at the last that is there and sorts by the address
// alone, which leaves it to chance whether the pair is found: the longer goes last.
void sort_effects(std::vector<ghidra::EffectRecord>& effects) {
    std::ranges::sort(effects, [](const ghidra::EffectRecord& a, const ghidra::EffectRecord& b) {
        return a.getAddress() != b.getAddress() ? a.getAddress() < b.getAddress() : a.getSize() < b.getSize();
    });
}

// An action of ours can be put behind Ghidra's, and with this between them.
template <auto kMember>
struct ReachActions {
    friend std::vector<ghidra::Action*>& actions_of(ghidra::ActionGroup& group) { return group.*kMember; }
};
template struct ReachActions<&ghidra::ActionGroup::list>;
std::vector<ghidra::Action*>& actions_of(ghidra::ActionGroup& group);

// What it notes of a function for when it starts again outlasts the analysis, and only it can take that back.
template <auto kClear>
struct ReachOverrides {
    friend void clear(ghidra::Override& overrides) { (overrides.*kClear)(); }
};
template struct ReachOverrides<&ghidra::Override::clear>;
void clear(ghidra::Override& overrides);

// Nor does it let anybody else have the last word on what is printed.
template <auto kEmit, auto kLowest>
struct ReachPrinting {
    friend ghidra::Emit*& lowest_of(ghidra::PrintLanguage& print) {
        return dynamic_cast<ghidra::EmitPrettyPrint&>(*(print.*kEmit)).*kLowest;
    }
};
template struct ReachPrinting<&ghidra::PrintLanguage::emit, &ghidra::EmitPrettyPrint::lowlevel>;
ghidra::Emit*& lowest_of(ghidra::PrintLanguage& print);

template <auto kSpace>
struct ReachSpaces {
    friend ghidra::AddrSpace*& data_space_of(ghidra::AddrSpaceManager& spaces) { return spaces.*kSpace; }
};
template struct ReachSpaces<&ghidra::AddrSpaceManager::defaultdataspace>;
ghidra::AddrSpace*& data_space_of(ghidra::AddrSpaceManager& spaces);

template <auto kSetFlags>
struct ReachVarnode {
    friend void set_flags(ghidra::Varnode& v, ghidra::uint4 flags) { (v.*kSetFlags)(flags); }
};
template struct ReachVarnode<&ghidra::Varnode::setFlags>;
void set_flags(ghidra::Varnode& v, ghidra::uint4 flags);

template <auto kInput>
struct ReachInput {
    friend ghidra::ParamList*& input_of(ghidra::ProtoModel& model) { return model.*kInput; }
};
template struct ReachInput<&ghidra::ProtoModel::input>;
ghidra::ParamList*& input_of(ghidra::ProtoModel& model);

template <auto kTrials>
struct ReachTrials {
    friend std::vector<ghidra::ParamTrial>& trials_of(ghidra::ParamActive& active) { return active.*kTrials; }
};
template struct ReachTrials<&ghidra::ParamActive::trial>;
std::vector<ghidra::ParamTrial>& trials_of(ghidra::ParamActive& active);

// Convention::from_the_last. Of a function without a prototype the arguments that were found are in the same order as with
// one, so that what the C shows can be made into it.
class FromTheLast : public ghidra::ParamListStandard {
   public:
    explicit FromTheLast(const ghidra::ParamListStandard& list) : ParamListStandard(list) {}
    void assignMap(const ghidra::PrototypePieces& prototype, ghidra::TypeFactory& types,
                   std::vector<ghidra::ParameterPieces>& result) const override {
        ghidra::PrototypePieces backwards = prototype;
        std::ranges::reverse(backwards.intypes);
        ParamListStandard::assignMap(backwards, types, result);
        // (before them are the result and, for one too large for registers, the pointer to where it goes)
        std::reverse(result.end() - std::ptrdiff_t(prototype.intypes.size()), result.end());
    }
    void fillinMap(ghidra::ParamActive* active) const override {
        ParamListStandard::fillinMap(active);  // (which sorts them each time)
        std::ranges::reverse(trials_of(*active));
    }
    ghidra::ParamList* clone() const override { return new FromTheLast(*this); }
};

class Image : public ghidra::LoadImage {
   public:
    explicit Image(const Program& program) : LoadImage("program"), program_(program) {}

    void loadFill(ghidra::uint1* to, ghidra::int4 size, const ghidra::Address& address) override {
        if (!program_.read(uint32_t(address.getOffset()), {to, size_t(size)})) {
            std::ostringstream os;
            os << "there is nothing at " << std::hex << address.getOffset();
            throw ghidra::DataUnavailError(os.str());
        }
    }
    std::string getArchType() const override { return "program"; }
    void adjustVma(long) override {}

   private:
    const Program& program_;
};

ghidra::VarnodeData in_space(ghidra::AddrSpace* space, uint64_t offset, uint32_t size) {
    ghidra::VarnodeData v;
    v.space = space;
    v.offset = offset;
    v.size = size;
    return v;
}

// Hands a Block over. `place` says where one of our varnodes is among Ghidra's spaces.
template <class Place>
void emit(const pcode::Block& block, ghidra::PcodeEmit& to, const ghidra::Address& at, ghidra::AddrSpace* constant,
          ghidra::AddrSpace* ram, Place&& place) {
    for (const pcode::Op& op : block.ops()) {
        std::array<ghidra::VarnodeData, std::tuple_size_v<decltype(pcode::Op::in)> + 1> in;
        int count = 0;
        if (op.code == pcode::OpCode::Load || op.code == pcode::OpCode::Store) {
            // the space, first, as a pointer in a constant: Ghidra's own encoding
            in[0] = in_space(constant, uint64_t(reinterpret_cast<uintptr_t>(ram)), sizeof(ram));
            count = 1;
        }
        for (size_t k = 0; k < op.inputs; k++) {
            in.at(size_t(count++)) = place(op.in.at(k));
        }
        ghidra::VarnodeData out = place(op.out);
        to.dump(at, ghidra::OpCode(op.code), op.out.size != 0 ? &out : nullptr, in.data(), count);
    }
}

// Where Ghidra has a Sleigh.
class Translator : public ghidra::Translate {
   public:
    explicit Translator(Program& program) : program_(program) {}

    void initialize(ghidra::DocumentStorage&) override {
        using ghidra::AddrSpace;
        const Language& l = program_.language();
        const bool big = l.order == std::endian::big;
        const ghidra::uint4 address_size = l.segment.empty() ? l.pointer_size : 4;
        setBigEndian(big);
        alignment = l.alignment;
        insertSpace(new ghidra::ConstantSpace(this, this));
        insertSpace(new ghidra::OtherSpace(this, this, ghidra::OtherSpace::INDEX));
        insertSpace(new ghidra::UniqueSpace(this, this, numSpaces(), 0));
        // a delay of one: registers are resolved before memory
        insertSpace(new AddrSpace(this, this, ghidra::IPTR_PROCESSOR, kRam, big, address_size, 1, numSpaces(),
                                  AddrSpace::hasphysical, 1, 1));
        setDefaultCodeSpace(getSpaceByName(kRam)->getIndex());
        insertSpace(new AddrSpace(this, this, ghidra::IPTR_PROCESSOR, kRegister, big, 2, 1, numSpaces(),
                                  AddrSpace::hasphysical, 0, 0));
        setUniqueBase(0x1000);  // past those of an instruction
        for (const Register& r : l.registers) {
            const auto data = in_space(getSpaceByName(kRegister), r.offset, r.size);
            by_name_[str(r.name)] = data;
            by_place_[data] = str(r.name);
        }
    }

    const ghidra::VarnodeData& getRegister(const std::string& name) const override {
        const auto it = by_name_.find(name);
        if (it == by_name_.end()) {
            throw ghidra::LowlevelError("no register is named " + name);
        }
        return it->second;
    }
    // The register at a place, or the smallest that contains it.
    std::string getRegisterName(ghidra::AddrSpace* base, ghidra::uintb offset, ghidra::int4 size) const override {
        const std::string* best = nullptr;
        uint32_t best_size = ~0u;
        for (const auto& [place, name] : by_place_) {
            if (place.space == base && place.offset <= offset && offset + ghidra::uintb(size) <= place.offset + place.size &&
                place.size < best_size) {
                best = &name;
                best_size = place.size;
            }
        }
        return best != nullptr ? *best : std::string();
    }
    std::string getExactRegisterName(ghidra::AddrSpace* base, ghidra::uintb offset, ghidra::int4 size) const override {
        const auto it = by_place_.find(in_space(base, offset, uint32_t(size)));
        return it != by_place_.end() ? it->second : std::string();
    }
    void getAllRegisters(std::map<ghidra::VarnodeData, std::string>& all) const override { all = by_place_; }
    void getUserOpNames(std::vector<std::string>& names) const override {
        for (const std::string_view name : program_.language().user_operations) {
            names.push_back(str(name));
        }
    }

    ghidra::int4 instructionLength(const ghidra::Address& at) const override {
        return ghidra::int4(fetch(at).length);
    }
    ghidra::int4 oneInstruction(ghidra::PcodeEmit& to, const ghidra::Address& at) const override {
        Program::Instruction in = fetch(at);
        if (!in.meaning) {
            Fetched& unknown = fetched[uint32_t(at.getOffset())] = {};
            unknown.length = in.length;
            unknown.goes_on = false;
            unknown.unknown = true;
            throw ghidra::UnimplError("not described: " + in.text, ghidra::int4(in.length));
        }
        if (const auto ops = in.meaning->ops(); !ops.empty() && ops.back().code == pcode::OpCode::Branch) {
            const pcode::Varnode to_there = ops.back().in[0];
            if (to_there.space == pcode::Space::Ram && to_there.offset != within &&
                functions->contains(static_cast<uint32_t>(to_there.offset))) {
                in.meaning->change_last(pcode::OpCode::Call);
                in.meaning->add(pcode::OpCode::Return, {}, {pcode::constant(0, 1)});
                tails.emplace(uint32_t(at.getOffset()), uint32_t(to_there.offset));
            }
        }
        std::optional<pcode::Block> into_next;
        if (const uint32_t next = uint32_t(at.getOffset()) + in.length;
            next != within && functions->contains(next) && goes_to(*in.meaning, next)) {
            const bool ends = ends_with_a_call(*in.meaning) && !returning.contains(uint32_t(at.getOffset())) &&
                              !returning.contains(uint32_t(in.meaning->ops().back().in[0].offset));
            into_next = stopped_before(*in.meaning, next, false);
            in.meaning = ends ? stopped_before(*in.meaning, next, ends) : *into_next;
            if (!ends) {
                tails.emplace(uint32_t(at.getOffset()), next);
            }
        }
        ghidra::AddrSpace* const ram = getDefaultCodeSpace();
        ghidra::AddrSpace* const registers = getSpaceByName(kRegister);
        const ghidra::VarnodeData& stack = getRegister(str(program_.language().stack_pointer));
        const auto of = [&](const pcode::Block& meaning) {
            return fetched_from(in.length, meaning, {uint32_t(stack.offset), uint32_t(stack.offset) + stack.size - 1},
                                pushed_by_call(meaning));
        };
        Fetched& kept = fetched[uint32_t(at.getOffset())] = of(*in.meaning);
        if (into_next) {
            kept.turns = of(*into_next).turns;  // whether it ends there is for whoever knows what it calls
        }
        const auto place = [&](const pcode::Varnode& v) {
            switch (v.space) {
                case pcode::Space::Const: return in_space(getConstantSpace(), v.offset, v.size);
                case pcode::Space::Ram: return in_space(ram, v.offset, v.size);
                case pcode::Space::Register: return in_space(registers, v.offset, v.size);
                case pcode::Space::Unique: return in_space(getUniqueSpace(), v.offset, v.size);
            }
            throw ghidra::LowlevelError("a varnode in no space");
        };
        for (const pcode::Block& block : with_inlined(*in.meaning, kept.inlined)) {
            emit(block, to, at, getConstantSpace(), ram, place);
        }
        return ghidra::int4(in.length);
    }
    ghidra::int4 printAssembly(ghidra::AssemblyEmit& to, const ghidra::Address& at) const override {
        const Program::Instruction in = fetch(at);
        const size_t space = in.text.find(' ');
        to.dump(at, in.text.substr(0, space), space == std::string::npos ? "" : in.text.substr(space + 1));
        return ghidra::int4(in.length);
    }

    // The instructions that were asked for: flow is followed once, at the start of an analysis.
    mutable Code fetched;
    mutable Jumps tails;  // to one of `functions`
    // where they are known to start
    mutable std::shared_ptr<const std::set<uint32_t>> functions = std::make_shared<std::set<uint32_t>>();
    mutable uint32_t within = 0;           // the one that is being looked at
    // Functions that are known to return, and the instructions that call them through a pointer
    mutable std::set<uint32_t> returning;
    mutable std::set<uint32_t> inlined;  // functions whose code stands in place of a call of them

    // What the function at `address` does, from its start to its return, an instruction in each. Throws
    // std::runtime_error if there is more than one way through it.
    std::vector<pcode::Block> straight(uint32_t address) const {
        std::set<uint32_t> seen;
        return straight(address, seen);
    }

   private:
    std::vector<pcode::Block> straight(uint32_t address, std::set<uint32_t>& calling) const {
        const auto refuse = [address](uint32_t at, const char* why) {
            std::ostringstream os;
            os << std::hex << std::uppercase << address << " cannot be inline: at " << at << " it " << why;
            return std::runtime_error(os.str());
        };
        if (!calling.insert(address).second) {
            throw refuse(address, "calls itself");
        }
        std::vector<pcode::Block> out;
        std::set<uint32_t> seen;
        for (uint32_t at = address;;) {
            const Program::Instruction in = program_.instruction(at);
            if (!in.meaning) {
                throw refuse(at, "is not described");
            }
            if (!seen.insert(at).second) {
                throw refuse(at, "goes round");
            }
            const std::span<const pcode::Op> ops = in.meaning->ops();
            const auto leaves = [](const pcode::Op& op) {
                using pcode::OpCode;
                return op.code == OpCode::Return || op.code == OpCode::BranchInd ||
                       ((op.code == OpCode::Branch || op.code == OpCode::CBranch) && op.in[0].space == pcode::Space::Ram);
            };
            const auto way = std::ranges::find_if(ops, leaves);
            if (way == ops.end()) {
                append(out, *in.meaning, calling);
                at += in.length;
                continue;
            }
            const bool last = way + 1 == ops.end();
            if (!last || way->code == pcode::OpCode::CBranch || way->code == pcode::OpCode::BranchInd) {
                throw refuse(at, "branches");
            }
            pcode::Block rest = *in.meaning;
            rest.remove_last();
            if (way->code == pcode::OpCode::Return) {
                const Language& l = program_.language();
                if (const int pushed = l.conventions[program_.convention_of(address)].pushed_by_call; pushed != 0) {
                    // what the caller has back by the convention, of a call
                    const ghidra::VarnodeData& r = getRegister(str(l.stack_pointer));
                    const pcode::Varnode stack{pcode::Space::Register, uint8_t(r.size), uint32_t(r.offset)};
                    rest.add(pcode::OpCode::IntAdd, stack, {stack, pcode::constant(uint32_t(pushed), uint8_t(r.size))});
                }
                out.push_back(rest);
                break;
            }
            const uint32_t to = way->in[0].offset;
            if (functions->contains(to) && !inlined.contains(to)) {  // whose return is this one's
                rest.add(pcode::OpCode::Call, {}, {way->in[0]});
                out.push_back(rest);
                break;
            }
            out.push_back(rest);
            at = to;
        }
        calling.erase(address);
        return out;
    }
    void append(std::vector<pcode::Block>& out, const pcode::Block& meaning, std::set<uint32_t>& calling) const {
        out.push_back(meaning);
        const auto ops = meaning.ops();
        if (ops.empty() || ops.back().code != pcode::OpCode::Call || !inlined.contains(ops.back().in[0].offset)) {
            return;
        }
        out.back().remove_last();
        std::ranges::move(straight(ops.back().in[0].offset, calling), std::back_inserter(out));
    }
    // A call that ends the function has a return behind it.
    std::vector<pcode::Block> with_inlined(const pcode::Block& meaning, bool& is_one) const {
        const auto ops = meaning.ops();
        const auto call = std::ranges::find_if(ops, [this](const pcode::Op& op) {
            return op.code == pcode::OpCode::Call && op.in[0].offset != within && inlined.contains(op.in[0].offset);
        });
        const bool skips = std::ranges::contains(ops, pcode::OpCode::CBranch, &pcode::Op::code);
        if (call == ops.end() || skips) {
            return {meaning};
        }
        is_one = true;
        pcode::Block before = meaning;
        while (before.ops().size() > size_t(call - ops.begin())) {
            before.remove_last();
        }
        std::vector<pcode::Block> out{before};
        std::set<uint32_t> calling{within};
        std::ranges::move(straight(call->in[0].offset, calling), std::back_inserter(out));
        if (call + 1 != ops.end()) {
            out.emplace_back().add(pcode::OpCode::Return, {}, {pcode::constant(0, 1)});
        }
        return out;
    }
    int32_t pushed_by_call(const pcode::Block& meaning) const {
        size_t convention = 0;
        for (const pcode::Op& op : meaning.ops()) {
            if (op.code == pcode::OpCode::Call) {
                convention = program_.convention_of(op.in[0].offset);
            }
        }
        return program_.language().conventions[convention].pushed_by_call;
    }
    static bool goes_to(const pcode::Block& meaning, uint32_t next) {
        const Fetched does = fetched_from(0, meaning, {}, 0);
        return does.goes_on || std::ranges::contains(does.jumps, next);  // (a condition that is not met is a jump)
    }
    static bool ends_with_a_call(const pcode::Block& meaning) {
        const std::span<const pcode::Op> ops = meaning.ops();
        return !ops.empty() && (ops.back().code == pcode::OpCode::Call || ops.back().code == pcode::OpCode::CallInd);
    }
    // Of an instruction with another function at `next`, behind it, which it jumps to; or not, if it `ends` with a call
    // (unless that is known to return, a compiler knew that it does not).
    static pcode::Block stopped_before(const pcode::Block& meaning, uint32_t next, bool ends) {
        const std::span<const pcode::Op> ops = meaning.ops();
        const auto end = uint32_t(ops.size());
        const uint32_t jump = end + (ends ? 1 : 0);
        bool skips = false;
        pcode::Block out;
        for (uint32_t k = 0; k < end; k++) {
            const pcode::Op& op = ops[k];
            out.add(op.code, op.out, {});
            for (size_t n = 0; n < op.inputs; n++) {
                pcode::Varnode v = op.in.at(n);
                if (n == 0 && op.code == pcode::OpCode::CBranch &&
                    (v.space == pcode::Space::Ram ? v.offset == next : k + v.offset == end)) {
                    v = pcode::constant(jump - k, 4);
                    skips = true;
                }
                out.add_input(v);
            }
        }
        if (ends) {
            out.add(pcode::OpCode::Return, {}, {pcode::constant(0, 1)});
        }
        if (!ends || skips) {
            out.add(pcode::OpCode::Call, {}, {{pcode::Space::Ram, 4, next}});
            out.add(pcode::OpCode::Return, {}, {pcode::constant(0, 1)});
        }
        return out;
    }
    Program::Instruction fetch(const ghidra::Address& at) const {
        Program::Instruction in = program_.instruction(uint32_t(at.getOffset()));
        if (in.length == 0) {
            throw ghidra::BadDataError("there is no instruction there");
        }
        return in;
    }

    Program& program_;
    std::map<std::string, ghidra::VarnodeData> by_name_;
    std::map<ghidra::VarnodeData, std::string> by_place_;
};

// ---------------------------------------------------------------------------------- P-code to run
class InjectionContext : public ghidra::InjectContext {
   public:
    void encode(ghidra::Encoder&) const override {}
};

// What the segment operation computes: the decompiler runs it where both operands are constants.
class Expansion : public ghidra::ExecutablePcode {
   public:
    Expansion(ghidra::Architecture* owner, const std::string& from, const std::string& called, const Language& l)
        : ExecutablePcode(owner, from, called), language_(l) {}

    void inject(ghidra::InjectContext& context, ghidra::PcodeEmit& to) const override {
        // the operands are ours to tell apart: registers 0 and 1, which nothing else here is
        constexpr pcode::Varnode kPage{pcode::Space::Register, 2, 0};
        constexpr pcode::Varnode kOffset{pcode::Space::Register, 2, 2};
        constexpr pcode::Varnode kResult{pcode::Space::Register, 4, 4};
        pcode::Block block;
        block.add(pcode::OpCode::Copy, kResult, {language_.expand_segment(block, kPage, kOffset)});
        const ghidra::Architecture& g = *context.glb;
        emit(block, to, context.baseaddr, g.getConstantSpace(), g.getDefaultCodeSpace(), [&](const pcode::Varnode& v) {
            if (v == kPage || v == kOffset) {
                return context.inputlist.at(v == kPage ? 0 : 1);
            }
            if (v == kResult) {
                return context.output.at(0);
            }
            constexpr uint32_t kTemporaries = 0x200;  // past the operands
            return v.is_const() ? in_space(g.getConstantSpace(), v.offset, v.size)
                                : in_space(g.getUniqueSpace(), kTemporaries + v.offset, v.size);
        });
    }
    void decode(ghidra::Decoder& decoder) override {
        const ghidra::uint4 element = decoder.openElement();
        decodePayloadAttributes(decoder);
        decodePayloadParams(decoder);
        decoder.closeElementSkipping(element);
    }
    void printTemplate(std::ostream& os) const override { os << language_.segment; }

   private:
    const Language& language_;
};

class Injections : public ghidra::PcodeInjectLibrary {
   public:
    Injections(ghidra::Architecture* owner, const Language& l) : PcodeInjectLibrary(owner, 0), language_(l) {
        context_.glb = owner;
    }
    ghidra::int4 manualCallFixup(const std::string&, const std::string&) override { return none(); }
    ghidra::int4 manualCallOtherFixup(const std::string&, const std::string&, const std::vector<std::string>&,
                                      const std::string&) override {
        return none();
    }
    ghidra::InjectContext& getCachedContext() override { return context_; }
    const std::vector<ghidra::OpBehavior*>& getBehaviors() override {
        if (behaviors_.empty()) {
            glb->collectBehaviors(behaviors_);
        }
        return behaviors_;
    }

   private:
    ghidra::int4 allocateInject(const std::string& source, const std::string& name, ghidra::int4 type) override {
        if (type != ghidra::InjectPayload::EXECUTABLEPCODE_TYPE) {
            return none();
        }
        injection.push_back(new Expansion(glb, source, name, language_));  // the base class deletes it
        return ghidra::int4(injection.size()) - 1;
    }
    void registerInject(ghidra::int4 id) override { registerExeScript(injection.at(size_t(id))->getName(), id); }
    [[noreturn]] static ghidra::int4 none() { throw ghidra::LowlevelError("only a segment operation is injected"); }

    const Language& language_;
    InjectionContext context_;
    std::vector<ghidra::OpBehavior*> behaviors_;
};

// ------------------------------------------------------------------------------------- tables
// table[i] with a near table is a load from i * 2 + 675h. Ghidra looks at that constant once, before the types that
// show it to be the pointer there are known. This looks again when they are.
class TableBases : public ghidra::Action {
   public:
    using Found = std::map<ghidra::Address, ghidra::Datatype*>;  // and what is read there

    TableBases(Range where, Found& unnamed) : Action(0, "tablebases", kGroup), where_(where), unnamed_(unnamed) {}

    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new TableBases(where_, unnamed_) : nullptr;
    }

    ghidra::int4 apply(ghidra::Funcdata& f) override {
        if (!f.hasTypeRecoveryStarted()) {
            return 0;
        }
        for (ghidra::PcodeOp* const op : all(f, ghidra::CPUI_INT_ADD)) {
            count += name(f, *op) ? 1 : 0;
        }
        for (ghidra::PcodeOp* const op : all(f, ghidra::CPUI_SUBPIECE)) {
            count += shorten(f, *op) ? 1 : 0;
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "typerecovery";

    static std::vector<ghidra::PcodeOp*> all(const ghidra::Funcdata& f, ghidra::OpCode code) {
        std::vector<ghidra::PcodeOp*> out;
        std::copy_if(f.beginOpAlive(), f.endOpAlive(), std::back_inserter(out),
                     [code](const ghidra::PcodeOp* op) { return op->code() == code; });
        return out;
    }

    // &global, as a near pointer that `op` becomes. Ghidra makes far ones, and then prints a cast at each use.
    // The constant is the whole address, for whoever looks it up.
    static void near_address(ghidra::Funcdata& f, ghidra::PcodeOp& op, ghidra::Datatype& globals, ghidra::uintb whole) {
        const ghidra::Architecture& g = *f.getArch();
        const ghidra::int4 size = op.getOut()->getSize();
        ghidra::Varnode* const base = f.newConstant(size, 0);
        base->updateType(g.types->getTypePointer(size, &globals, 1), true, true);
        set_flags(*base, ghidra::Varnode::spacebase);
        ghidra::Varnode* const offset = f.newConstant(ghidra::int4(g.getDefaultDataSpace()->getAddrSize()), whole);
        offset->setSymbolCheck(ghidra::Varnode::symcheck_complete);
        f.opSetOpcode(&op, ghidra::CPUI_PTRSUB);
        f.opSetInput(&op, base, 0);
        f.opSetInput(&op, offset, 1);
    }

    static bool shorten(ghidra::Funcdata& f, ghidra::PcodeOp& op) {
        ghidra::Architecture& g = *f.getArch();
        const ghidra::PcodeOp* const by = op.getIn(0)->getDef();
        if (by == nullptr || by->code() != ghidra::CPUI_PTRSUB || !by->getIn(0)->isConstant() ||
            !by->getIn(0)->isSpacebase() || !by->getIn(1)->isConstant() || op.getIn(1)->getOffset() != 0 ||
            op.getOut()->getTypeDefFacing()->getMetatype() != ghidra::TYPE_PTR) {
            return false;
        }
        const ghidra::uintb far = by->getIn(1)->getOffset();
        ghidra::uintb whole = 0;
        const ghidra::int4 size = op.getOut()->getSize();
        if (g.resolveConstant(g.getDefaultDataSpace(), far & ghidra::calc_mask(size), size, op.getAddr(), whole).isInvalid() ||
            whole != far) {
            return false;  // the offset in another page
        }
        near_address(f, op, *static_cast<ghidra::TypePointer*>(by->getIn(0)->getType())->getPtrTo(), far);
        return true;
    }

    bool name(ghidra::Funcdata& f, ghidra::PcodeOp& op) {
        ghidra::Architecture& g = *f.getArch();
        ghidra::AddrSpace* const space = g.getDefaultDataSpace();
        const ghidra::int4 slot = op.getIn(1)->isConstant() ? 1 : 0;
        const ghidra::Varnode& base = *op.getIn(slot);
        const ghidra::Varnode& index = *op.getIn(1 - slot);
        // A pointer that is extended is one into the first page, whatever a near one's is: an AVR's flash.
        const ghidra::PcodeOp* const user = op.getOut()->loneDescend();
        const bool extended = user != nullptr && user->code() == ghidra::CPUI_INT_ZEXT;
        const ghidra::Datatype* const pointer = (extended ? user : &op)->getOut()->getTypeDefFacing();
        if (!base.isConstant() || base.getOffset() == 0 || base.getSize() != space->getMinimumPtrSize() ||
            index.isConstant() || index.isSpacebase() || pointer->getMetatype() != ghidra::TYPE_PTR ||
            index.getTypeReadFacing(&op)->getMetatype() == ghidra::TYPE_PTR) {
            return false;
        }
        ghidra::uintb whole = 0;
        const ghidra::Address at =
            g.resolveConstant(space, base.getOffset(), extended ? user->getOut()->getSize() : base.getSize(), op.getAddr(), whole);
        if (at.isInvalid()) {
            return false;
        }
        const ghidra::Scope& globals = *g.symboltab->getGlobalScope();
        const ghidra::MapEntry* const entry = globals.queryContainer(at, 1, ghidra::Address());
        if (entry == nullptr) {
            if (at.getOffset() >= where_.first && at.getOffset() <= where_.last) {
                unnamed_.try_emplace(at, static_cast<const ghidra::TypePointer*>(pointer)->getPtrTo());
            }
            return false;
        }
        // Inside of a table is a field of its elements, or table[i - 1]. Inside of a number is chance.
        const ghidra::type_metatype of = entry->getSymbol()->getType()->getMetatype();
        const auto inside = ghidra::int4(at.getOffset() - entry->getAddr().getOffset());
        if (inside != 0 && of != ghidra::TYPE_ARRAY && of != ghidra::TYPE_STRUCT) {
            return false;
        }
        const auto before = [&](ghidra::OpCode code) -> ghidra::PcodeOp& {
            ghidra::PcodeOp* const made = f.newOp(2, op.getAddr());
            f.opSetOpcode(made, code);
            f.newUniqueOut(base.getSize(), made);
            f.opInsertBefore(made, &op);
            return *made;
        };
        ghidra::PcodeOp* table = nullptr;
        {
            ghidra::PcodeOp& made = before(ghidra::CPUI_PTRSUB);
            near_address(f, made, *g.types->getTypeSpacebase(space, globals.getId()), whole - ghidra::uintb(inside));
            const ghidra::Symbol& symbol = *entry->getSymbol();
            made.getOut()->updateType(g.types->getTypePointerStripArray(base.getSize(), symbol.getType(), 1),
                                      symbol.isTypeLocked() && of != ghidra::TYPE_UNKNOWN, false);
            table = &made;
        }
        if (inside != 0) {
            ghidra::PcodeOp& made = before(ghidra::CPUI_INT_ADD);
            ghidra::Varnode* const offset = f.newConstant(base.getSize(), ghidra::uintb(inside));
            offset->setSymbolCheck(ghidra::Varnode::symcheck_complete);
            f.opSetInput(&made, table->getOut(), 0);
            f.opSetInput(&made, offset, 1);
            table = &made;
        }
        f.opSetInput(&op, table->getOut(), slot);
        if (slot == 1) {
            f.opSwapInput(&op, 0, 1);
        }
        return true;
    }

    Range where_;
    Found& unnamed_;
};

// Of a register pair that is read, Ghidra makes two reads, and does not expect that the instruction that read it was
// found to be unreachable meanwhile: it follows a null pointer. Those that nobody reads go before that.
class UnreadPairs : public ghidra::Action {
   public:
    UnreadPairs() : Action(0, "unreadpairs", kGroup) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new UnreadPairs : nullptr;
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        const ghidra::AddrSpace* const pairs = f.getArch()->getJoinSpace();
        for (auto it = f.beginLoc(f.getArch()->getJoinSpace()); it != f.endLoc() && (*it)->getSpace() == pairs;) {
            ghidra::Varnode* const v = *it++;
            if (v->isFree() && v->hasNoDescend()) {
                f.deleteVarnode(v);
            }
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "base";
};

// Ghidra may find that it took dead code away too early, and that it has to start again; but it goes on to the end
// first. Not with this behind what finds it.
class StartAgain : public ghidra::Action {
   public:
    struct Now {};  // is thrown

    StartAgain() : Action(0, "startagain", kGroup) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new StartAgain : nullptr;
    }
    void reset(ghidra::Funcdata& f) override {
        known_ = delays(f);
        Action::reset(f);
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        if (!f.isJumptableRecoveryOn() && delays(f) != known_) {
            throw Now{};
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "base";

    static int delays(ghidra::Funcdata& f) {
        int out = 0;
        for (int k = 0; k < f.getArch()->numSpaces(); k++) {
            ghidra::AddrSpace* const space = f.getArch()->getSpace(k);
            out += space != nullptr && f.getOverride().hasDeadcodeDelay(space) ? 1 : 0;
        }
        return out;
    }

    int known_ = 0;
};

// Notes what memory the code goes to, before Ghidra takes away what comes to nothing: what is declared there can matter
// all the same.
class GoesTo : public ghidra::Action {
   public:
    explicit GoesTo(std::set<uint32_t>& places) : Action(0, "goesto", kGroup), places_(places) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new GoesTo(places_) : nullptr;
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        ghidra::AddrSpace* const ram = f.getArch()->getDefaultCodeSpace();
        for (auto it = f.beginLoc(ram); it != f.endLoc() && (*it)->getSpace() == ram; ++it) {
            places_.insert(uint32_t((*it)->getOffset()));
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "base";

    std::set<uint32_t>& places_;
};

// A call through a constant has that in a register that an argument could be in. Where nothing says what the function
// takes, that is no reason to think that it takes its own address.
class NotItsOwnAddress : public ghidra::Action {
   public:
    NotItsOwnAddress(const Code& code, Program& program)
        : Action(0, "notitsownaddress", kGroup), code_(code), program_(program) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new NotItsOwnAddress(code_, program_) : nullptr;
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        for (int k = 0; k < f.numCalls(); k++) {
            ghidra::FuncCallSpecs& call = *f.getCallSpecs(k);
            const ghidra::PcodeOp& op = *call.getOp();
            const auto in = code_.find(uint32_t(op.getAddr().getOffset()));
            if (!call.isInputActive() || in == code_.end() || !in->second.calls_a_pointer) {
                continue;
            }
            const auto to = constant(*op.getIn(0));
            const uint32_t entry = uint32_t(call.getEntryAddress().getOffset());
            ghidra::ParamActive& trials = *call.getActiveInput();
            for (int n = 0; n < trials.getNumTrials(); n++) {
                ghidra::ParamTrial& trial = trials.getTrial(n);
                if (trial.getSlot() >= op.numInput()) {
                    continue;
                }
                const auto value = constant(*op.getIn(trial.getSlot()));
                // (a pointer may have one bit more than the address)
                if (value && (value == to || (op.code() == ghidra::CPUI_CALL && *value - entry < 2 &&
                                              program_.code_at(*value) == entry))) {
                    trial.markNoUse();
                }
            }
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "protorecovery";

    static std::optional<uint32_t> constant(const ghidra::Varnode& v) {
        const ghidra::Varnode* from = &v;
        while (from->isWritten() && from->getDef()->code() == ghidra::CPUI_COPY) {
            from = from->getDef()->getIn(0);
        }
        return from->isConstant() ? std::optional(uint32_t(from->getOffset())) : std::nullopt;
    }

    const Code& code_;
    Program& program_;
};

// Two of Ghidra's rules can go on for ever: one makes a pointer into a variable of a sum, the other undoes it. After
// many more rounds than any function takes (35, of 2,500), the one that undoes is told to stop.
class NotForEver : public ghidra::Action {
   public:
    NotForEver() : Action(0, "notforever", kGroup) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new NotForEver : nullptr;
    }
    void reset(ghidra::Funcdata& f) override {
        rounds_ = 0;
        f.getArch()->allacts.getCurrent()->enableRule(kUndoes);
        Action::reset(f);
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        if (++rounds_ == kEnough) {
            f.getArch()->allacts.getCurrent()->disableRule(kUndoes);
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "base";
    static constexpr const char* kUndoes = "ptrsubundo";
    static constexpr int kEnough = 100;

    int rounds_ = 0;
};

// What a function saves on the stack for its caller is no variable of its own. Ghidra knows that of a register that is
// saved whole. This is for half of a pair, and for a condition register whose bits are registers.
class SavedParts : public ghidra::Action {
   public:
    SavedParts() : Action(0, "savedparts", kGroup) {}
    Action* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new SavedParts : nullptr;
    }
    ghidra::int4 apply(ghidra::Funcdata& f) override {
        ghidra::ScopeLocal& locals = *f.getScopeLocal();
        for (auto it = f.beginOpAlive(); it != f.endOpAlive(); ++it) {
            ghidra::Varnode* const to = (*it)->getOut();
            if ((*it)->code() == ghidra::CPUI_COPY && locals.isUnaffectedStorage(to) && is_the_callers(*(*it)->getIn(0))) {
                locals.markNotMapped(to->getSpace(), to->getOffset(), to->getSize(), false);
            }
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "localrecovery";

    // Whether a register that is the caller's is in it, as the function was given it.
    static bool is_the_callers(const ghidra::Varnode& v) {
        if (!v.isWritten()) {
            return v.isInput() && v.isUnaffected();
        }
        const ghidra::PcodeOp& from = *v.getDef();
        const ghidra::OpCode code = from.code();
        if (code == ghidra::CPUI_INT_OR) {
            return is_the_callers(*from.getIn(0)) || is_the_callers(*from.getIn(1));
        }
        const bool part = code == ghidra::CPUI_SUBPIECE || code == ghidra::CPUI_INT_ZEXT || code == ghidra::CPUI_INT_LEFT ||
                          code == ghidra::CPUI_INT_NOTEQUAL;
        return part && is_the_callers(*from.getIn(0));
    }
};

// The middle of two pieces: of A and B put together, the end of A and the start of B. Ghidra leaves that be. It comes from
// words that share a register, as a CPU08's H:X and X:A do.
class AcrossPieces : public ghidra::Rule {
   public:
    AcrossPieces() : Rule(kGroup, 0, "acrosspieces") {}
    Rule* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new AcrossPieces : nullptr;
    }
    void getOpList(std::vector<ghidra::uint4>& codes) const override { codes.push_back(ghidra::CPUI_SUBPIECE); }

    ghidra::int4 applyOp(ghidra::PcodeOp* op, ghidra::Funcdata& f) override {
        ghidra::PcodeOp* const join = op->getIn(0)->isWritten() ? op->getIn(0)->getDef() : nullptr;
        if (join == nullptr || join->code() != ghidra::CPUI_PIECE) {
            return 0;
        }
        ghidra::Varnode* const high = join->getIn(0);
        ghidra::Varnode* const low = join->getIn(1);
        const int skipped = int(op->getIn(1)->getOffset());
        const int of_low = low->getSize() - skipped;
        const int of_high = op->getOut()->getSize() - of_low;
        const auto usable = [](const ghidra::Varnode* v) { return !v->isFree() || v->isConstant(); };
        if (of_low <= 0 || of_high <= 0 || !usable(high) || !usable(low)) {
            return 0;
        }
        const auto part = [&](ghidra::Varnode* v, int size, int from) {
            if (size == v->getSize()) {
                return v;
            }
            ghidra::PcodeOp* const take = f.newOp(2, op->getAddr());
            f.opSetOpcode(take, ghidra::CPUI_SUBPIECE);
            ghidra::Varnode* const out = f.newUniqueOut(size, take);
            f.opSetInput(take, v, 0);
            f.opSetInput(take, f.newConstant(4, uint32_t(from)), 1);
            f.opInsertBefore(take, op);
            return out;
        };
        ghidra::Varnode* const first = part(high, of_high, 0);
        ghidra::Varnode* const second = part(low, of_low, skipped);
        f.opSetOpcode(op, ghidra::CPUI_PIECE);
        f.opSetInput(op, first, 0);
        f.opSetInput(op, second, 1);
        return 1;
    }

   private:
    static constexpr const char* kGroup = "analysis";
};

// A signed division by a power of two as a PowerPC does it: srawi, whose carry says that ones were lost from a negative
// number, and addze: (x >> n) + (x < 0 && (x & (2^n - 1)) != 0).
class ShiftAndCarry : public ghidra::Rule {
   public:
    ShiftAndCarry() : Rule(kGroup, 0, "shiftandcarry") {}
    Rule* clone(const ghidra::ActionGroupList& groups) const override {
        return groups.contains(kGroup) ? new ShiftAndCarry : nullptr;
    }
    void getOpList(std::vector<ghidra::uint4>& codes) const override { codes.push_back(ghidra::CPUI_INT_ADD); }

    ghidra::int4 applyOp(ghidra::PcodeOp* op, ghidra::Funcdata& f) override {
        for (const int k : {0, 1}) {
            ghidra::PcodeOp* const shift = made_by(op->getIn(k), ghidra::CPUI_INT_SRIGHT);
            ghidra::PcodeOp* const carry = made_by(op->getIn(1 - k), ghidra::CPUI_INT_ZEXT);
            if (shift == nullptr || carry == nullptr || !shift->getIn(1)->isConstant()) {
                continue;
            }
            ghidra::Varnode* const x = shift->getIn(0);
            const uint64_t n = shift->getIn(1)->getOffset();
            // (one less than the width is the sign: the divisor would be negative)
            if (x->isFree() || n == 0 || n + 1 >= uint64_t(x->getSize()) * 8 || !lost_ones(carry->getIn(0), x, n)) {
                continue;
            }
            f.opSetOpcode(op, ghidra::CPUI_INT_SDIV);
            f.opSetInput(op, x, 0);
            f.opSetInput(op, f.newConstant(x->getSize(), uint64_t{1} << n), 1);
            return 1;
        }
        return 0;
    }

   private:
    static constexpr const char* kGroup = "analysis";

    static ghidra::PcodeOp* made_by(ghidra::Varnode* v, ghidra::OpCode code) {
        return v->isWritten() && v->getDef()->code() == code ? v->getDef() : nullptr;
    }
    static bool lost_ones(ghidra::Varnode* v, const ghidra::Varnode* x, uint64_t n) {
        ghidra::PcodeOp* const both = made_by(v, ghidra::CPUI_BOOL_AND);
        if (both == nullptr) {
            return false;
        }
        for (const int k : {0, 1}) {
            ghidra::PcodeOp* const negative = made_by(both->getIn(k), ghidra::CPUI_INT_SLESS);
            ghidra::PcodeOp* const ones = made_by(both->getIn(1 - k), ghidra::CPUI_INT_NOTEQUAL);
            ghidra::PcodeOp* const low = ones != nullptr ? made_by(ones->getIn(0), ghidra::CPUI_INT_AND) : nullptr;
            if (negative != nullptr && low != nullptr && negative->getIn(0) == x && negative->getIn(1)->constantMatch(0) &&
                ones->getIn(1)->constantMatch(0) && low->getIn(0) == x &&
                low->getIn(1)->constantMatch((uint64_t{1} << n) - 1)) {
                return true;
            }
        }
        return false;
    }
};

// ---------------------------------------------------------------------------------- C that defines a type
// The names in it that may be other types', as far as the order in which they are needed goes.
class Definition {
   public:
    std::string name;
    std::set<std::string> contained;
    std::set<std::string> pointed_to;

    Definition(std::string defined, std::string text) : name(std::move(defined)), text_(std::move(text)) {
        const auto in_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
        for (size_t at = 0; at < text_.size();) {
            size_t end = at + 1;
            while (in_word(text_[at]) && end < text_.size() && in_word(text_[end])) {
                end++;
            }
            if (std::isspace(static_cast<unsigned char>(text_[at])) == 0) {
                tokens_.push_back({at, text_.substr(at, end - at)});
            }
            at = end;
        }
        for (size_t k = 1; k + 1 < tokens_.size(); k++) {
            const std::string& next = tokens_[k + 1].text;
            if (next == "*") {
                pointed_to.insert(tokens_[k].text);
            } else if (in_word(next[0]) || (next == ")" && tokens_[k - 1].text == "(")) {
                contained.insert(tokens_[k].text);  // (or no type at all: `struct`, `int32_t`)
            }
        }
    }

    bool is(std::string_view kind) const {
        return tokens_.size() > 1 && tokens_[0].text == kind && tokens_[1].text == name;
    }
    // Ghidra's parser takes `struct NAME` only for a NAME that is not a type yet: without the `struct` of those that are,
    // and with another name for what is defined, if there is one.
    std::string text(const std::function<bool(const std::string&)>& is_type, const std::string& defined) const {
        std::string out = text_;
        for (size_t k = tokens_.size(); k-- > 1;) {
            const Token& before = tokens_[k - 1];
            const Token& t = tokens_[k];
            if (k == 1 && !defined.empty()) {
                out.replace(t.at, t.text.size(), defined);
            } else if (k > 1 && (before.text == "struct" || before.text == "union") && is_type(t.text)) {
                out.replace(before.at, before.text.size(), before.text.size(), ' ');
            }
        }
        return out;
    }

   private:
    struct Token {
        size_t at;
        std::string text;
    };
    std::string text_;
    std::vector<Token> tokens_;
};

// ---------------------------------------------------------------------------------- all of it
// Ghidra's parser of C keeps what it is doing in globals, and its printer the number of the next token and its tables
// of operators: decompilers on other threads wait for each other there. The analysis shares nothing.
std::mutex shared_state;

class Machine : public ghidra::Architecture {
   public:
    explicit Machine(Program& program) : program_(program) { archid = str(program.language().name); }

    const Translator& translator() const { return static_cast<const Translator&>(*translate); }
    Code& fetched() { return translator().fetched; }
    int pointer_size() const { return program_.language().pointer_size; }
    TableBases::Found unnamed_tables;
    std::set<uint32_t> goes_to;

    // The analyses there are: for the C, and what Ghidra does to find where a jump goes, without prototypes and types.
    static constexpr const char* kAll = "decompile";
    static constexpr const char* kFlow = "flow";

    void printWarning(const std::string& message) const override { SPDLOG_WARN("decompiler: {}", message); }

    // What `parse` makes of C. A pointer in it is as wide as the addresses of the data space, says Ghidra; where the
    // language's are near ones, that of the stack has the width.
    template <class F>
    auto parsed(F&& parse) {
        const std::scoped_lock lock(shared_state);
        ghidra::AddrSpace*& space = data_space_of(*this);
        const auto back = [&space](ghidra::AddrSpace* data) { space = data; };
        const std::unique_ptr<ghidra::AddrSpace, decltype(back)> restoring(space, back);
        if (space->getAddrSize() != uint32_t{program_.language().pointer_size}) {
            space = getStackSpace();
        }
        return parse();
    }

   private:
    using Store = ghidra::DocumentStorage;
    ghidra::Translate* buildTranslator(Store&) override { return new Translator(program_); }
    void buildLoader(Store&) override { loader = new Image(program_); }
    ghidra::PcodeInjectLibrary* buildPcodeInjectLibrary() override { return new Injections(this, program_.language()); }
    void buildTypegrp(Store&) override { types = new ghidra::TypeFactory(this); }
    void buildCoreTypes(Store&) override {
        types->setCoreType("void", 1, ghidra::TYPE_VOID, false);
        types->setCoreType("bool", 1, ghidra::TYPE_BOOL, false);
        types->setCoreType("uint8_t", 1, ghidra::TYPE_UINT, false);
        types->setCoreType("uint16_t", 2, ghidra::TYPE_UINT, false);
        types->setCoreType("uint32_t", 4, ghidra::TYPE_UINT, false);
        types->setCoreType("uint64_t", 8, ghidra::TYPE_UINT, false);
        types->setCoreType("int8_t", 1, ghidra::TYPE_INT, false);
        types->setCoreType("int16_t", 2, ghidra::TYPE_INT, false);
        types->setCoreType("int32_t", 4, ghidra::TYPE_INT, false);
        types->setCoreType("int64_t", 8, ghidra::TYPE_INT, false);
        types->setCoreType("float", 4, ghidra::TYPE_FLOAT, false);
        if (program_.language().double_size != 4) {
            types->setCoreType("double", program_.language().double_size, ghidra::TYPE_FLOAT, false);
        }
        types->setCoreType("undefined1", 1, ghidra::TYPE_UNKNOWN, false);
        types->setCoreType("undefined2", 2, ghidra::TYPE_UNKNOWN, false);
        types->setCoreType("undefined4", 4, ghidra::TYPE_UNKNOWN, false);
        types->setCoreType("undefined8", 8, ghidra::TYPE_UNKNOWN, false);
        types->setCoreType("code", 1, ghidra::TYPE_CODE, false);
        types->setCoreType("char", 1, ghidra::TYPE_INT, true);
        types->cacheCoreTypes();
    }
    void buildCommentDB(Store&) override { commentdb = new ghidra::CommentDatabaseInternal(); }
    void buildStringManager(Store&) override { stringManager = new ghidra::StringManagerUnicode(this, 2048); }
    void buildConstantPool(Store&) override { cpool = new ghidra::ConstantPoolInternal(); }
    void buildContext(Store&) override { context = new ghidra::ContextInternal(); }
    void buildSymbols(Store&) override {}
    void buildSpecFile(Store&) override {}
    void modifySpaces(ghidra::Translate*) override {}
    void resolveArchitecture() override {}
    void buildAction(Store&) override {
        extra_pool_rules.push_back(new AcrossPieces);
        extra_pool_rules.push_back(new ShiftAndCarry);
        allacts.universalAction(this);
        // (as all of Ghidra's actions, before it takes those that decompiling needs)
        ghidra::Action* const loop = allacts.setCurrent("universal")->getSubAction("mainloop");
        auto& group = dynamic_cast<ghidra::ActionGroup&>(*loop);
        group.addAction(new TableBases(program_.language().tables, unnamed_tables));
        group.addAction(new SavedParts);
        group.addAction(new NotForEver);
        auto& actions = actions_of(group);
        const auto heritage = actions.insert(std::ranges::find(actions, "heritage", &ghidra::Action::getName),
                                             new UnreadPairs) + 1;
        actions.insert(actions.insert(heritage + 1, new StartAgain), new GoesTo(goes_to));
        actions.insert(std::ranges::find(actions, "activeparam", &ghidra::Action::getName),
                       new NotItsOwnAddress(fetched(), program_));
        allacts.resetDefaults();
        // (not under its own name: Ghidra goes through that one in the middle of this)
        allacts.cloneGroup("jumptable", kFlow);
    }

    Program& program_;
};

// Ghidra's exceptions share no base class with anybody's.
template <class F>
auto guarded(const char* what, F&& f) {
    try {
        return f();
    } catch (const ghidra::LowlevelError& e) {
        throw std::runtime_error(std::string(what) + ": " + e.explain);
    } catch (const ghidra::DecoderError& e) {
        throw std::runtime_error(std::string(what) + ": " + e.explain);
    }
}

void initialize_library() {
    static std::once_flag once;
    std::call_once(once, [] {
        ghidra::AttributeId::initialize();
        ghidra::ElementId::initialize();
        ghidra::CapabilityPoint::initializeAll();
    });
}

}  // namespace

namespace {

// Where a local variable is, as Local::place spells it.
struct Place {
    std::string space;  // "hash": `offset` is the hash
    uint64_t offset = 0;
    std::optional<uint32_t> at;
    int size = 0;
};

std::string to_text(const Place& p) {
    std::ostringstream os;
    os << p.space << ':' << std::hex << std::uppercase << p.offset;
    if (p.at) {
        os << '@' << *p.at;
    }
    os << ':' << p.size;
    return os.str();
}

Place parse_place(const std::string& text) {
    Place p;
    const auto bad = [&text] { return std::runtime_error("\"" + text + "\" is not a local variable's place"); };
    const auto number = [&](size_t from, size_t to) {
        uint64_t v = 0;
        const auto [end, error] = std::from_chars(text.data() + from, text.data() + to, v, 16);
        if (error != std::errc{} || end != text.data() + to) {
            throw bad();
        }
        return v;
    };
    const size_t first = text.find(':');
    const size_t last = text.rfind(':');
    if (first == std::string::npos || last == first) {
        throw bad();
    }
    const size_t at = std::min(text.find('@', first), last);
    p.space = text.substr(0, first);
    p.offset = number(first + 1, at);
    if (at != last) {
        p.at = uint32_t(number(at + 1, last));
    }
    p.size = int(number(last + 1, text.size()));
    if (p.size < 1 || (p.space != "register" && p.space != "stack" && p.space != "hash") || (p.space == "hash" && !p.at)) {
        throw bad();
    }
    return p;
}

struct Named {  // a local variable, by name_local
    Place place;
    std::string text;
    std::string name;
    ghidra::Datatype* type;
};

// What a constant used as a pointer points to: a far one is a page and an offset, not an address.
std::optional<ghidra::Address> resolved(const ghidra::PcodeOp& op, uint64_t pointer, int size) {
    ghidra::Architecture& g = *op.getParent()->getFuncdata()->getArch();
    ghidra::uintb whole = 0;
    const ghidra::Address to = g.resolveConstant(g.getDefaultDataSpace(), pointer, size, op.getAddr(), whole);
    return to.isInvalid() ? std::nullopt : std::optional(to);
}

// A pointer that is a constant, not one of the globals' addresses already: what it points to.
std::optional<ghidra::Address> pointed_to(const ghidra::PcodeOp& op, int slot) {
    const ghidra::Varnode* const v = op.getIn(slot);
    const int size = static_cast<const Machine&>(*op.getParent()->getFuncdata()->getArch()).pointer_size();
    if (!v->isConstant() || v->getSize() != size || v->getOffset() == 0 || op.code() == ghidra::CPUI_PTRSUB ||
        v->getHigh()->getType()->getMetatype() != ghidra::TYPE_PTR) {
        return std::nullopt;
    }
    return resolved(op, v->getOffset(), v->getSize());
}

ghidra::Symbol* symbol_of(const ghidra::Varnode* v) {
    return v->isAnnotation() || (v->isFree() && !v->isConstant()) ? nullptr : v->getHigh()->getSymbol();
}

void add_call(const ghidra::FuncCallSpecs& call, std::set<Reference>& out) {
    if (call.getOp()->code() == ghidra::CPUI_CALL) {
        out.insert({Reference::Kind::Call, uint32_t(call.getOp()->getAddr().getOffset()),
                    uint32_t(call.getEntryAddress().getOffset())});
    }
}

// Where in memory a variable is that has been given a place there; null for others.
class Places {
   public:
    const ghidra::Varnode* of(const ghidra::HighVariable& variable) {
        const auto [it, first] = known_.try_emplace(&variable, nullptr);
        if (first && variable.isAddrTied()) {
            it->second = variable.getTiedVarnode();
        }
        return it->second;
    }

   private:
    // To find one goes through all that the variable has.
    std::unordered_map<const ghidra::HighVariable*, const ghidra::Varnode*> known_;
};

// What an operation refers to in memory. Marker operations only join what others did.
void add_references(const ghidra::Funcdata& f, const ghidra::PcodeOp& op, ghidra::AddrSpace* ram, Places& places,
                    std::set<Reference>& out) {
    using Kind = Reference::Kind;
    if (op.isMarker() || op.isReturnCopy()) {
        return;
    }
    const auto at = uint32_t(op.getAddr().getOffset());
    const auto add = [&](Kind kind, uint64_t to) { out.insert({kind, at, uint32_t(to)}); };
    const auto add_of = [&](const ghidra::PcodeOp& by, Kind kind, uint64_t to) {
        out.insert({kind, uint32_t(by.getAddr().getOffset()), uint32_t(to)});
    };
    if (op.code() == ghidra::CPUI_CALL) {
        add_call(*f.getCallSpecs(&op), out);
    }
    for (int k = 0; k < op.numInput(); k++) {
        const ghidra::Varnode* const v = op.getIn(k);
        if (v->isAnnotation()) {
            if (op.code() == ghidra::CPUI_CALLOTHER && v->getSpace() == ram) {  // read_volatile, write_volatile
                add(op.getOut() != nullptr ? Kind::Read : Kind::Write, v->getOffset());
            }
        } else if (v->getSpace() == ram) {
            add(Kind::Read, v->getOffset());
        } else if (const auto to = pointed_to(op, k)) {
            add(Kind::Address, to->getOffset());
        }
    }
    if (op.code() == ghidra::CPUI_PTRSUB && op.getIn(0)->isConstant()) {  // &something, of the globals
        const ghidra::PcodeOp* const user = op.getOut()->loneDescend();
        const bool load = user != nullptr && user->code() == ghidra::CPUI_LOAD;
        const bool store = user != nullptr && user->code() == ghidra::CPUI_STORE && user->getIn(1) == op.getOut();
        if (const auto to = resolved(op, op.getIn(1)->getOffset(), op.getIn(1)->getSize())) {
            add_of(load || store ? *user : op, load ? Kind::Read : store ? Kind::Write : Kind::Address, to->getOffset());
        }
    }
    if (const ghidra::Varnode* const v = op.getOut(); v != nullptr && !v->isAnnotation()) {
        // What is written right before a call may be a temporary that the call's effects make a place in memory. It is
        // the same variable.
        const ghidra::Varnode* const place = v->getSpace() == ram ? v : places.of(*v->getHigh());
        if (place != nullptr && place->getSpace() == ram) {
            add(Kind::Write, place->getOffset());
        }
    }
}

// A value read from memory is, to the decompiler, read where it is used, and a word that is taken apart is read in parts.
// What the instructions say themselves goes before that; the decompiler's stays for what only its analysis resolved.
void by_instruction(const Code& code, std::set<Reference>& references) {
    using Kind = Reference::Kind;
    std::set<std::pair<Kind, uint32_t>> known;  // by the byte
    std::set<Reference> all;
    for (const auto& [at, instruction] : code) {
        for (const Fetched::Access& a : instruction.accesses) {
            all.insert({a.kind, at, a.to});
            for (uint32_t k = 0; k < a.size; k++) {
                known.emplace(a.kind, a.to + k);
            }
        }
    }
    for (const Reference& r : references) {
        const auto by = code.find(r.from);
        // An instruction that reads a place does not write it because the decompiler sets a word there in parts, nor the
        // other way round.
        const bool told = by != code.end() && std::ranges::any_of(by->second.accesses, [&](const Fetched::Access& a) {
                              return r.kind != Kind::Call && r.kind != Kind::Address && r.to - a.to < a.size;
                          });
        if (!known.contains({r.kind, r.to}) && !told) {
            all.insert(r);
        }
    }
    references = std::move(all);
}

// Not every warning is a doubt: this was told, and that is how it works.
bool says_nothing(std::string_view warning) {
    return warning == "WARNING: Subroutine does not return" ||
           warning.starts_with("WARNING: Restarted to delay deadcode elimination");
}

Flow flow_of(ghidra::Funcdata& f, const Code& code, uint32_t entry, const std::set<Reference>& references) {
    std::map<uint32_t, std::vector<uint32_t>> tables;
    for (int k = 0; k < f.numJumpTables(); k++) {
        const ghidra::JumpTable& table = *f.getJumpTable(k);
        auto& to = tables[uint32_t(table.getOpAddress().getOffset())];
        for (int n = 0; n < table.numEntries(); n++) {
            to.push_back(uint32_t(table.getAddressByIndex(n).getOffset()));
        }
    }
    std::map<uint32_t, uint32_t> through;
    std::set<uint32_t> several;
    for (const Reference& r : references) {
        const auto in = code.find(r.from);
        if (r.kind == Reference::Kind::Call && in != code.end() && in->second.calls_a_pointer &&
            in->second.calls_to != r.to && !through.emplace(r.from, r.to).second) {
            several.insert(r.from);
        }
    }
    std::erase_if(through, [&](const auto& call) { return several.contains(call.first); });
    return flow_of(code, entry, tables, through);
}

// The function's code, and what its instructions say of where it goes.
void add_code(const Code& code, const Jumps& tails, std::set<Reference>& references, Function& out) {
    // (not from its blocks: the decompiler joins and moves them)
    for (const auto& [at, instruction] : code) {
        const uint32_t length = instruction.length;
        out.jumps.insert(out.jumps.end(), instruction.jumps.begin(), instruction.jumps.end());
        if (!out.code.empty() && out.code.back().last + 1 == at) {
            out.code.back().last = at + length - 1;
        } else {
            out.code.push_back({at, at + length - 1});
        }
    }
    // The decompiler makes a call of what the same code jumps to a jump too, and does not know of one that was inline:
    // only the instructions still have it.
    for (const auto& [at, instruction] : code) {
        if (instruction.calls_to && (instruction.inlined || std::ranges::contains(out.jumps, *instruction.calls_to))) {
            references.insert({.kind = Reference::Kind::Call, .from = at, .to = *instruction.calls_to});
        }
    }
    std::map<uint32_t, bool> only_jumped_to;
    for (const Reference& r : references) {
        if (r.kind == Reference::Kind::Call) {
            const bool jump = tails.contains({r.from, r.to});
            only_jumped_to.try_emplace(r.to, jump).first->second &= jump;
        }
    }
    for (const auto& [to, only] : only_jumped_to) {
        if (only) {
            out.tails.push_back(to);
        }
    }
}

}  // namespace

struct Decompiler::Impl {
    explicit Impl(Program& p) : program(p), language(p.language()), machine(p) {
        processor = processor_spec(language);
        compiler = compiler_spec(language);
        ghidra::DocumentStorage store;
        store.registerTag(processor.get());
        store.registerTag(compiler.get());
        machine.init(store);
        machine.setPrintLanguage("c-language");
        for (const auto& [name, model] : machine.protoModels) {
            sort_effects(effects_of(*model));
            if (std::ranges::any_of(program.language().conventions,
                                    [&](const Convention& c) { return c.name == name && c.from_the_last; })) {
                ghidra::ParamList*& input = input_of(*model);
                const std::unique_ptr<ghidra::ParamList> forwards(input);
                input = new FromTheLast(dynamic_cast<const ghidra::ParamListStandard&>(*forwards));  // (the model's)
            }
        }
        auto recorder = std::make_unique<LineRecorder>();
        lines = recorder.get();
        ghidra::Emit*& lowest = lowest_of(*machine.print);
        delete lowest;
        lowest = recorder.release();  // the printer deletes it
        // A constant is an address where its type says so: of 16 bits, -400 would be the register at FE70h. One of 32 is
        // also if something is declared there.
        machine.infer_pointers = language.segment.empty() && language.pointer_size == 4;
        machine.funcptr_align = language.code_pointer_tag;
    }
    ghidra::Address at(uint32_t address) const { return {machine.getDefaultCodeSpace(), address}; }
    ghidra::Scope& globals() const { return *machine.symboltab->getGlobalScope(); }
    ghidra::Funcdata& function(uint32_t address, std::string name = {}) {
        if (ghidra::Funcdata* const known = globals().findFunction(at(address))) {
            return *known;
        }
        if (name.empty()) {
            machine.nameFunction(at(address), name);
        }
        ghidra::Funcdata& f = *globals().addFunction(at(address), name)->getFunction();
        set_convention(f.getFuncProto(), address);
        return f;
    }
    ghidra::ProtoModel* convention(uint32_t function) {
        return machine.getModel(str(language.conventions[program.convention_of(function)].name));
    }
    // Locked, or the decompiler goes back to the first of them; but for that one, which needs no lock.
    void set_convention(ghidra::FuncProto& prototype, uint32_t function) {
        ghidra::ProtoModel* const model = convention(function);
        prototype.setModel(model);
        prototype.setModelLock(model != machine.defaultfp);
    }
    ghidra::Funcdata& declared_function(uint32_t address, std::string name = {}) {
        ghidra::Funcdata& f = function(address, std::move(name));
        declared.insert(f.getSymbol());
        return f;
    }
    ghidra::Datatype* type(const std::string& text) {
        // as a parameter would be declared: an array's size goes behind the name
        const size_t bracket = std::min(text.find('['), text.size());
        std::istringstream in(text.substr(0, bracket) + " x" + text.substr(bracket));
        std::string name;
        return machine.parsed([&] { return ghidra::parse_type(in, name, &machine); });
    }

    // As type() reads it, or if it has no such name, as so many bytes.
    std::string type_name(ghidra::Datatype& t) {
        std::ostringstream text;
        t.printRaw(text);
        bool readable = false;
        try {
            readable = type(text.str()) == &t;
        } catch (const ghidra::LowlevelError&) {
        }
        const auto size = unsigned(t.getSize());
        return readable                              ? text.str()
               : std::has_single_bit(size) && size <= 8 ? "undefined" + std::to_string(size)
                                                     : "undefined1[" + std::to_string(size) + "]";
    }

    ghidra::Varnode* find(ghidra::Funcdata& f, const Place& p);
    Place place_of(ghidra::Funcdata& f, ghidra::Symbol& symbol, ghidra::Varnode* v) const;
    // Gives the variables that analysis found the names that are for them.
    void name_locals(ghidra::Funcdata& f, uint32_t address, Function& out);
    void locals(ghidra::Funcdata& f, Function& out);
    void analyse(ghidra::Funcdata& f, const char* how = Machine::kAll);
    std::vector<std::string> parameters(const ghidra::FuncProto& prototype);
    void expect(ghidra::Funcdata& f, const std::vector<std::string>& types);
    void expect_nothing(ghidra::Funcdata& f);
    void expect_kept(ghidra::FuncProto& prototype, const std::vector<std::string>& registers);
    std::vector<std::string> kept();
    // Symbols for what constants point to and nobody declared, as there would be had it been used directly.
    bool add_pointed_to(ghidra::Funcdata& f);
    // Functions for what is called through a constant (it is a call like any other, that only took more instructions),
    // for those it has pointers to, and for those whose convention is not the first.
    bool add_functions(ghidra::Funcdata& f);
    std::set<Reference> called_through_constants(ghidra::Funcdata& f);
    // Takes back a warning of names with '_' where there are none: of a read that came to nothing.
    void check_overlap_warning(const ghidra::Funcdata& f);
    // Parses it; `begun` is the type that has its name but no members yet, if others may point to it.
    void define(const Definition& definition, ghidra::Datatype* begun);
    // Leaves only what was declared, so that no function's C depends on which others were decompiled before it.
    void forget(ghidra::Funcdata& f);

    Program& program;
    const Language& language;
    std::unique_ptr<ghidra::Element> processor;
    std::unique_ptr<ghidra::Element> compiler;
    Machine machine;
    LineRecorder* lines = nullptr;
    std::map<uint32_t, std::vector<Named>> named;  // by function
    std::set<const ghidra::Symbol*> declared;      // functions and data
};

void Decompiler::Impl::analyse(ghidra::Funcdata& f, const char* how) {
    ghidra::Action* const action = machine.allacts.setCurrent(how);
    for (bool done = false; !done;) {  // (once more for each address space, at most)
        action->reset(f);
        try {
            if (action->perform(f) < 0) {
                throw std::runtime_error("decompiling: it stopped half way");
            }
            done = true;
        } catch (const StartAgain::Now&) {
            machine.clearAnalysis(&f);
        }
    }
}

std::vector<std::string> Decompiler::Impl::parameters(const ghidra::FuncProto& prototype) {
    std::vector<std::string> out;
    for (int k = 0; k < prototype.numParams(); k++) {
        out.push_back(type_name(*prototype.getParam(k)->getType()));
    }
    return out;
}

void Decompiler::Impl::expect(ghidra::Funcdata& f, const std::vector<std::string>& types) {
    ghidra::FuncProto& prototype = f.getFuncProto();
    ghidra::PrototypePieces pieces;
    pieces.model = convention(uint32_t(f.getAddress().getOffset()));
    pieces.outtype = machine.types->getTypeVoid();
    for (const std::string& text : types) {
        pieces.intypes.push_back(type(text));
        pieces.innames.emplace_back();
    }
    pieces.firstVarArgSlot = -1;
    prototype.setPieces(pieces);
    // only what goes in: what comes out is for the caller's code to show
    prototype.setOutputLock(false);
    prototype.clearUnlockedOutput();
}

void Decompiler::Impl::expect_nothing(ghidra::Funcdata& f) {
    ghidra::FuncProto& prototype = f.getFuncProto();
    prototype.setInputLock(false);
    set_convention(prototype, uint32_t(f.getAddress().getOffset()));
    prototype.clearUnlockedInput();
}

void Decompiler::Impl::expect_kept(ghidra::FuncProto& prototype, const std::vector<std::string>& registers) {
    auto& effects = effects_of(prototype);
    effects.clear();  // those of its model
    if (registers.empty()) {
        return;
    }
    std::vector<ghidra::EffectRecord> all;
    for (const std::string& name : registers) {
        all.emplace_back(machine.translate->getRegister(name), ghidra::EffectRecord::unaffected);
    }
    const size_t count = all.size();
    for (auto it = prototype.effectBegin(); it != prototype.effectEnd(); ++it) {
        // (one that is to be changed goes, also as the low half of a long result)
        const bool replaced = std::any_of(all.begin(), all.begin() + ptrdiff_t(count),
                                          [&](const ghidra::EffectRecord& e) { return e.getAddress() == it->getAddress(); });
        if (!replaced || it->getType() == ghidra::EffectRecord::unaffected) {
            all.push_back(*it);
        }
    }
    sort_effects(all);
    effects = std::move(all);
}

std::vector<std::string> Decompiler::Impl::kept() {
    std::vector<std::string> out;
    const auto& code = machine.fetched();
    if (std::ranges::any_of(code, [](const auto& entry) { return entry.second.calls_a_pointer; })) {
        return out;
    }
    const Convention& c = language.conventions.front();
    for (const auto& names : {c.clobbered, c.arguments}) {
        for (const std::string_view name : names) {
            const ghidra::VarnodeData& r = machine.translate->getRegister(str(name));
            const Fetched::Bytes bytes{uint32_t(r.offset), uint32_t(r.offset) + r.size - 1};
            const bool changed = std::ranges::any_of(code, [&bytes](const auto& entry) {
                return std::ranges::any_of(entry.second.registers, [&bytes](const Fetched::Bytes& w) { return w.overlaps(bytes); });
            });
            if (!changed) {
                out.push_back(str(name));
            }
        }
    }
    return out;
}

bool Decompiler::Impl::add_pointed_to(ghidra::Funcdata& f) {
    TableBases::Found wanted = std::exchange(machine.unnamed_tables, {});
    for (auto it = f.beginOpAlive(); it != f.endOpAlive(); ++it) {
        for (int k = 0; k < (*it)->numInput(); k++) {
            if (const auto to = pointed_to(**it, k)) {
                const auto& pointer = static_cast<const ghidra::TypePointer&>(*(*it)->getIn(k)->getHigh()->getType());
                wanted.try_emplace(*to, pointer.getPtrTo());
            }
        }
    }
    bool added = false;
    for (const auto& [to, type] : wanted) {
        const bool sized = type->getSize() > 0 && type->getMetatype() != ghidra::TYPE_VOID && type->getMetatype() != ghidra::TYPE_CODE;
        ghidra::Datatype* const one = machine.types->getBase(1, ghidra::TYPE_UNKNOWN);
        ghidra::Datatype* const t = sized && globals().findOverlap(to, type->getSize()) == nullptr ? type : one;
        if (to.getOffset() + uint64_t(t->getSize()) - 1 > to.getSpace()->getHighest()) {
            continue;  // not all of it is before the end of memory: where a loop starts that adds before it reads
        }
        if (globals().findOverlap(to, t->getSize()) == nullptr) {
            ghidra::int4 index = 0;
            const std::string name = globals().buildVariableName(to, ghidra::Address(), t, index,
                                                                     ghidra::Varnode::addrtied | ghidra::Varnode::persist);
            globals().addSymbol(name, t, to, ghidra::Address());
            added = true;
        } else if (const auto* const known = globals().findOverlap(to, 1); known != nullptr && !declared.contains(known->getSymbol())) {
            added = true;  // the function's own accesses showed it, after the pointer was looked at
        }
    }
    return added;
}

std::set<Reference> Decompiler::Impl::called_through_constants(ghidra::Funcdata& f) {
    std::set<Reference> out;
    for (int k = 0; k < f.numCalls(); k++) {
        const ghidra::PcodeOp& op = *f.getCallSpecs(k)->getOp();
        const ghidra::Varnode* to = op.getIn(0);
        while (to->isWritten() && to->getDef()->code() == ghidra::CPUI_COPY) {
            to = to->getDef()->getIn(0);
        }
        if (op.code() == ghidra::CPUI_CALLIND && to->isConstant()) {
            const uint32_t address = program.code_at(uint32_t(to->getOffset()));
            if (program.instruction(address).length != 0) {
                out.insert({Reference::Kind::Call, uint32_t(op.getAddr().getOffset()), address});
            }
        }
    }
    return out;
}

bool Decompiler::Impl::add_functions(ghidra::Funcdata& f) {
    bool added = false;
    for (const Reference& r : called_through_constants(f)) {
        if (globals().findFunction(at(r.to)) == nullptr) {
            function(r.to);
            added = true;
        }
    }
    for (const auto& [from, instruction] : machine.fetched()) {  // (a call has its function's convention, if there is one)
        if (instruction.calls_to && program.convention_of(*instruction.calls_to) != 0 &&
            globals().findFunction(at(*instruction.calls_to)) == nullptr) {
            function(*instruction.calls_to);
            added = true;
        }
    }
    const std::set<uint32_t>& known = *machine.translator().functions;
    for (auto it = f.beginOpAlive(); it != f.endOpAlive(); ++it) {
        for (int k = 0; k < (*it)->numInput(); k++) {
            const ghidra::Varnode& v = *(*it)->getIn(k);
            const auto value = uint32_t(v.getOffset());
            if (v.isConstant() && v.getSize() == language.pointer_size && known.contains(value) &&
                globals().findFunction(at(value)) == nullptr) {
                function(value);
                added = true;
            }
        }
    }
    return added;
}

void Decompiler::Impl::check_overlap_warning(const ghidra::Funcdata& f) {
    const auto is_it = [](const ghidra::Comment& c) { return c.getText().contains("Globals starting with '_'"); };
    ghidra::CommentDatabase& comments = *machine.commentdb;
    const auto end = comments.endComment(f.getAddress());
    const auto warning = std::find_if(comments.beginComment(f.getAddress()), end,
                                      [&](const auto* c) { return is_it(*c); });
    if (warning == end) {
        return;
    }
    const auto overlaps = [&](const ghidra::Varnode* v) {
        if (v == nullptr || v->getSpace() != machine.getDefaultCodeSpace() || v->isAnnotation()) {
            return false;
        }
        const ghidra::MapEntry* const there = globals().findOverlap(v->getAddr(), 1);
        return there != nullptr && v->getOffset() + ghidra::uintb(v->getSize()) >
                                       there->getAddr().getOffset() + ghidra::uintb(there->getSize());
    };
    for (auto it = f.beginOpAlive(); it != f.endOpAlive(); ++it) {
        if ((*it)->isMarker() || (*it)->isReturnCopy()) {
            continue;  // these are not in the C
        }
        for (int k = 0; k < (*it)->numInput(); k++) {
            if (overlaps((*it)->getIn(k))) {
                return;
            }
        }
        if (overlaps((*it)->getOut())) {
            return;
        }
    }
    comments.deleteComment(*warning);
}

void Decompiler::Impl::forget(ghidra::Funcdata& f) {
    machine.clearAnalysis(&f);
    clear(f.getOverride());
    std::set<ghidra::Symbol*> found;
    for (auto it = globals().begin(); it != globals().end(); ++it) {
        ghidra::Symbol* const symbol = (*it)->getSymbol();
        if (!declared.contains(symbol)) {
            found.insert(symbol);
        }
    }
    for (ghidra::Symbol* const symbol : found) {
        globals().removeSymbol(symbol);
    }
}

ghidra::Varnode* Decompiler::Impl::find(ghidra::Funcdata& f, const Place& p) {
    if (p.space == "hash") {
        ghidra::DynamicHash hash;
        return hash.findVarnode(&f, at(*p.at), p.offset);
    }
    const ghidra::Address where(machine.getSpaceByName(p.space), p.offset);
    if (!p.at) {
        const auto first = f.beginLoc(p.size, where);
        if (first != f.endLoc(p.size, where) && !(*first)->isFree()) {
            return *first;
        }
        // The code has an array or a struct in parts, or only its address: any use of the variable that is there.
        const ghidra::SymbolEntry* const entry = f.getScopeLocal()->findAddr(where, ghidra::Address());
        if (entry == nullptr || entry->getSize() != p.size) {
            return nullptr;
        }
        const auto use = std::find_if(f.beginLoc(), f.endLoc(), [&](ghidra::Varnode* v) { return symbol_of(v) == entry->getSymbol(); });
        return use != f.endLoc() ? *use : nullptr;
    }
    // what the function starts with is set, to Ghidra, just before its first instruction
    return at(*p.at) == f.getAddress() + -1 ? f.findVarnodeInput(p.size, where) : f.findVarnodeWritten(p.size, where, at(*p.at));
}

Place Decompiler::Impl::place_of(ghidra::Funcdata& f, ghidra::Symbol& symbol, ghidra::Varnode* v) const {
    if (const ghidra::SymbolEntry* const entry = symbol.numEntries() > 0 ? symbol.getMapEntry(0) : nullptr;
        entry != nullptr && !entry->isDynamic() && !entry->isConflict()) {
        const auto& mapped = static_cast<const ghidra::MapEntry&>(*entry);
        const std::string& space = mapped.getAddr().getSpace()->getName();
        if (space == "register" || space == "stack") {
            const ghidra::Address use = entry->getFirstUseAddress();
            return {space, mapped.getAddr().getOffset(),
                    use.isInvalid() ? std::nullopt : std::optional(uint32_t(use.getOffset())), entry->getSize()};
        }
    }
    ghidra::DynamicHash hash;
    hash.uniqueHash(v, &f);
    return {"hash", hash.getHash(), uint32_t(hash.getAddress().getOffset()), v->getSize()};
}

void Decompiler::Impl::name_locals(ghidra::Funcdata& f, uint32_t address, Function& out) {
    for (const Named& n : named[address]) {
        ghidra::Varnode* const v = find(f, n.place);
        ghidra::Symbol* const symbol = v != nullptr ? symbol_of(v) : nullptr;
        if (symbol == nullptr || symbol->getScope() != f.getScopeLocal() || (n.type != nullptr && symbol->getType() != n.type)) {
            out.not_found.push_back(n.text);
        } else if (!n.name.empty() && symbol->getName() != n.name) {
            f.getScopeLocal()->renameSymbol(symbol, f.getScopeLocal()->makeNameUnique(n.name));
        }
    }
}

void Decompiler::Impl::locals(ghidra::Funcdata& f, Function& out) {
    std::map<ghidra::Symbol*, ghidra::Varnode*> found;
    for (auto it = f.beginLoc(); it != f.endLoc(); ++it) {
        ghidra::Symbol* const symbol = symbol_of(*it);
        if (symbol != nullptr && symbol->getScope() == f.getScopeLocal() && !(*it)->isConstant()) {
            found.try_emplace(symbol, *it);
        }
    }
    std::vector<const ghidra::Symbol*> variables;
    for (const auto& [symbol, v] : found) {
        const bool parameter = symbol->getCategory() == ghidra::Symbol::function_parameter;
        const Place place = place_of(f, *symbol, v);
        if (place.space != "hash" || place.offset != 0) {  // (a hash of 0: there is no telling it from others)
            out.locals.push_back({symbol->getName(), type_name(*symbol->getType()), to_text(place), parameter, {}});
            variables.push_back(symbol);
        }
    }
    std::vector<std::vector<Holder>> held = holders(f, machine.fetched(), variables, language);
    for (size_t k = 0; k < variables.size(); k++) {
        out.locals[k].holders = std::move(held[k]);
    }
    std::ranges::sort(out.locals, {}, &Local::name);
}

Decompiler::Decompiler(Program& program) {
    initialize_library();
    guarded("setting up the decompiler", [&] {
        const std::scoped_lock lock(shared_state);
        impl_ = std::make_unique<Impl>(program);
    });
}
Decompiler::~Decompiler() = default;

void Decompiler::Impl::define(const Definition& definition, ghidra::Datatype* begun) {
    ghidra::TypeFactory& types = *machine.types;
    const std::string spare = begun != nullptr ? definition.name + "__defined" : "";
    std::istringstream in(definition.text([&](const std::string& n) { return types.findByName(n) != nullptr; }, spare));
    machine.parsed([&] { ghidra::parse_C(&machine, in); });
    if (begun == nullptr) {
        return;
    }
    const auto discard = [&types](ghidra::Datatype* t) { types.destroyType(t); };
    const std::unique_ptr<ghidra::Datatype, decltype(discard)> made(types.findByName(spare), discard);
    // Its members go to the one that others point to already, to be given their places again.
    std::vector<ghidra::TypeField> fields;
    const auto take = [&fields](ghidra::TypeField field) {
        field.offset = -1;
        fields.push_back(std::move(field));
    };
    if (auto* const structure = dynamic_cast<ghidra::TypeStruct*>(begun)) {
        const auto& from = dynamic_cast<const ghidra::TypeStruct&>(*made);
        std::vector<ghidra::TypeBitField> placed;
        for (int k = 0; k < from.numBitFields(); k++) {
            placed.push_back(from.getBitField(k));
        }
        // as they were written: by the member that they come before, the first at the least significant bit
        std::ranges::sort(placed, {}, [](const auto& b) { return std::pair(b.bits.byteOffset, b.bits.leastSigBit); });
        std::vector<ghidra::TypeBitField> bits;
        for (const ghidra::TypeBitField& b : placed) {
            const auto before = std::count_if(from.beginField(), from.endField(),
                                              [&b](const auto& field) { return field.offset < b.bits.byteOffset; });
            bits.emplace_back(int(before), b.bits.numBits, b.bits.isBigEndian, b.name, b.type);
        }
        std::for_each(from.beginField(), from.endField(), take);
        types.assignRawFields(structure, fields, bits);
    } else {
        const auto& from = dynamic_cast<const ghidra::TypeUnion&>(*made);
        for (int k = 0; k < from.numDepend(); k++) {
            take(*from.getField(k));
        }
        types.assignRawFields(dynamic_cast<ghidra::TypeUnion*>(begun), fields);
    }
}

void Decompiler::add_types(std::vector<std::pair<std::string, std::string>> definitions) {
    std::vector<Definition> all;
    for (auto& [name, text] : definitions) {
        all.emplace_back(name, std::move(text));
    }
    // What is pointed to need not be known yet, only that it is a struct or a union: so they can point to each other. (Only
    // these, for the name of a type is no longer one that a member can have.)
    std::map<std::string, ghidra::Datatype*> begun;
    for (const Definition& d : all) {
        if (std::ranges::any_of(all, [&](const Definition& other) { return other.pointed_to.contains(d.name); })) {
            guarded(("type " + d.name).c_str(), [&] {
                if (d.is("struct")) {
                    begun[d.name] = impl_->machine.types->getTypeStruct(d.name);
                } else if (d.is("union")) {
                    begun[d.name] = impl_->machine.types->getTypeUnion(d.name);
                }
            });
        }
    }
    // One that contains another has to come after it: go round until nothing more can be added.
    while (!all.empty()) {
        std::set<std::string> missing;
        for (const Definition& d : all) {
            missing.insert(d.name);
        }
        std::string first_problem;
        const size_t removed = std::erase_if(all, [&](const Definition& d) {
            const auto contains = [&](const std::string& other) { return missing.contains(other); };
            const auto points_to = [&](const std::string& other) { return contains(other) && !begun.contains(other); };
            if (std::ranges::any_of(d.contained, contains) || std::ranges::any_of(d.pointed_to, points_to)) {
                return false;
            }
            const auto it = begun.find(d.name);
            try {
                guarded(("type " + d.name).c_str(), [&] { impl_->define(d, it != begun.end() ? it->second : nullptr); });
            } catch (const std::runtime_error& e) {
                if (first_problem.empty()) {
                    first_problem = e.what();
                }
                return false;
            }
            if (impl_->machine.types->findByName(d.name) == nullptr) {
                throw std::runtime_error("type " + d.name + ": its definition defines something else");
            }
            missing.erase(d.name);
            return true;
        });
        if (removed == 0) {
            throw std::runtime_error(!first_problem.empty() ? first_problem
                                                            : "type " + all.front().name + ": it is made of itself");
        }
    }
}

void Decompiler::declare_function(uint32_t address, const std::string& name, const std::string& prototype) {
    guarded("declaring a function", [&] {
        ghidra::Funcdata& f = impl_->declared_function(address, name);
        if (prototype.empty()) {
            return;
        }
        std::string text = prototype;
        if (constexpr std::string_view kInline = "inline "; text.starts_with(kInline)) {
            text.erase(0, kInline.size());
            impl_->machine.translator().inlined.insert(address);
        }
        if (text.find(';') == std::string::npos) {
            text += ';';
        }
        std::istringstream in(text);
        ghidra::PrototypePieces pieces;
        impl_->machine.parsed([&] { ghidra::parse_protopieces(pieces, in, &impl_->machine); });
        if (pieces.model == impl_->machine.defaultfp) {
            pieces.model = impl_->convention(address);
        }
        f.getFuncProto().setPieces(pieces);
        if (f.getFuncProto().hasInputErrors()) {
            throw std::runtime_error("no place in the convention for its arguments");
        }
    });
}

void Decompiler::expect_functions(std::shared_ptr<const std::set<uint32_t>> at) {
    impl_->machine.translator().functions = std::move(at);
}

uint32_t Decompiler::size_of(const std::string& type) {
    return guarded(("type " + type).c_str(), [&] { return uint32_t(impl_->type(type)->getSize()); });
}

Type Decompiler::describe(const std::string& text) {
    return guarded(("type " + text).c_str(), [&] {
        ghidra::Datatype& t = *impl_->type(text);
        Type out;
        out.size = uint32_t(t.getSize());
        const auto members = [&](auto begin, auto end) {
            for (auto it = begin; it != end; ++it) {
                out.members.push_back({it->name, impl_->type_name(*it->type), uint32_t(it->offset)});
            }
        };
        if (t.isEnumType()) {  // (its metatype is an integer's)
            const auto& e = dynamic_cast<const ghidra::TypeEnum&>(t);
            out.kind = Type::Kind::Enum;
            for (auto it = e.beginEnum(); it != e.endEnum(); ++it) {
                out.values.emplace_back(it->second, it->first);
            }
            return out;
        }
        switch (t.getMetatype()) {
            case ghidra::TYPE_VOID: out.kind = Type::Kind::Void; break;
            case ghidra::TYPE_BOOL: out.kind = Type::Kind::Bool; break;
            case ghidra::TYPE_INT: out.kind = Type::Kind::Signed; break;
            case ghidra::TYPE_UINT: out.kind = Type::Kind::Unsigned; break;
            case ghidra::TYPE_FLOAT: out.kind = Type::Kind::Float; break;
            case ghidra::TYPE_CODE: out.kind = Type::Kind::Code; break;
            case ghidra::TYPE_PTR:
                out.kind = Type::Kind::Pointer;
                out.of = impl_->type_name(*dynamic_cast<const ghidra::TypePointer&>(t).getPtrTo());
                break;
            case ghidra::TYPE_ARRAY: {
                const auto& a = dynamic_cast<const ghidra::TypeArray&>(t);
                out.kind = Type::Kind::Array;
                out.of = impl_->type_name(*a.getBase());
                out.count = uint32_t(a.numElements());
                break;
            }
            case ghidra::TYPE_STRUCT: {
                const auto& s = dynamic_cast<const ghidra::TypeStruct&>(t);
                out.kind = Type::Kind::Struct;
                members(s.beginField(), s.endField());
                break;
            }
            case ghidra::TYPE_UNION: {
                const auto& u = dynamic_cast<const ghidra::TypeUnion&>(t);
                out.kind = Type::Kind::Union;
                for (int k = 0; k < u.numDepend(); k++) {
                    out.members.push_back({u.getField(k)->name, impl_->type_name(*u.getField(k)->type), 0});
                }
                break;
            }
            case ghidra::TYPE_UNKNOWN:
            case ghidra::TYPE_ENUM_INT:
            case ghidra::TYPE_ENUM_UINT:
            case ghidra::TYPE_SPACEBASE:
            case ghidra::TYPE_PTRREL:
            case ghidra::TYPE_PARTIALENUM:
            case ghidra::TYPE_PARTIALSTRUCT:
            case ghidra::TYPE_PARTIALUNION:
                break;
        }
        return out;
    });
}

void Decompiler::declare_data(uint32_t address, const std::string& name, const std::string& type) {
    guarded(("declaring " + name).c_str(), [&] {
        ghidra::Datatype* const t = impl_->type(type.empty() ? "undefined" + std::to_string(impl_->language.int_size) : type);
        ghidra::Scope& scope = impl_->globals();
        if (const ghidra::MapEntry* const other = scope.findOverlap(impl_->at(address), t->getSize())) {
            throw std::runtime_error("its " + std::to_string(t->getSize()) + " bytes overlap " + other->getSymbol()->getName());
        }
        const uint32_t inherited = impl_->machine.symboltab->getProperty(impl_->at(address));
        ghidra::Symbol* const symbol = scope.addSymbol(name, t, impl_->at(address), ghidra::Address())->getSymbol();
        const uint32_t type_lock = type.empty() ? 0 : uint32_t{ghidra::Varnode::typelock};
        scope.setAttribute(symbol, inherited | ghidra::Varnode::namelock | type_lock);
        impl_->declared.insert(symbol);
    });
}

void Decompiler::declare_volatile(Range range) {
    impl_->machine.symboltab->setPropertyRange(
        ghidra::Varnode::volatil, ghidra::Range(impl_->machine.getDefaultCodeSpace(), range.first, range.last));
}

void Decompiler::comment(uint32_t function, uint32_t at, const std::string& text) {
    const uint32_t kind = function == at ? ghidra::Comment::header : ghidra::Comment::user2;
    impl_->machine.commentdb->addComment(kind, impl_->at(function), impl_->at(at), text);
}

void Decompiler::override_switch(uint32_t function, uint32_t at, const std::vector<uint32_t>& targets) {
    guarded("overriding a switch", [&] {
        std::vector<ghidra::Address> table;
        for (const uint32_t target : targets) {
            table.push_back(impl_->at(target));
        }
        impl_->declared_function(function).installJumpTable(impl_->at(at))->setOverride(table, ghidra::Address(), 0, 0);
    });
}

void Decompiler::name_local(uint32_t function, const std::string& place, const std::string& name, const std::string& type) {
    guarded("a local variable", [&] {
        const Place p = parse_place(place);
        ghidra::Datatype* const t = type.empty() ? nullptr : impl_->type(type);
        if (t != nullptr) {
            if (t->getSize() != p.size) {
                throw std::runtime_error(type + " is " + std::to_string(t->getSize()) + " bytes, and " + place + " " +
                                         std::to_string(p.size));
            }
            // A type has to be there before the analysis, a name can come after it.
            ghidra::ScopeLocal& scope = *impl_->declared_function(function).getScopeLocal();
            const std::string symbol_name = name.empty() ? scope.buildUndefinedName() : name;
            const ghidra::Address use = p.at ? impl_->at(*p.at) : ghidra::Address();
            ghidra::Symbol* const symbol =
                p.space == "hash" ? scope.addDynamicSymbol(symbol_name, t, use, p.offset)
                                  : scope.addSymbol(symbol_name, t, {impl_->machine.getSpaceByName(p.space), p.offset}, use)->getSymbol();
            const uint32_t name_lock = name.empty() ? 0 : uint32_t{ghidra::Varnode::namelock};
            scope.setAttribute(symbol, ghidra::Varnode::typelock | name_lock);
        }
        impl_->named[function].push_back({p, place, name, t});
    });
}

Function Decompiler::decompile(uint32_t pointer, const std::vector<Callee>& callees, Extent extent) {
    return guarded("decompiling", [&] {
        Machine& m = impl_->machine;
        const uint32_t address = impl_->program.enter(pointer);
        ghidra::Funcdata& f = impl_->function(address);
        const auto leave = [&](void*) {
            for (const Callee& c : callees) {
                ghidra::Funcdata* const known =
                    c.address != address ? impl_->globals().findFunction(impl_->at(c.address)) : nullptr;
                if (known != nullptr) {
                    if (c.parameters) {
                        impl_->expect_nothing(*known);
                    }
                    impl_->expect_kept(known->getFuncProto(), {});
                    known->getFuncProto().setNoReturn(false);
                }
            }
            impl_->forget(f);
        };
        for (const Callee& c : callees) {
            const ghidra::Funcdata* const known = impl_->globals().findFunction(impl_->at(c.address));
            if (c.parameters && known != nullptr && known->getFuncProto().isInputLocked()) {
                throw std::runtime_error("what a function takes is given, and it has a prototype");
            }
        }
        const std::unique_ptr<Machine, decltype(leave)> leaving(&m, leave);
        m.translator().returning.clear();
        for (const Callee& c : callees) {
            if (c.address == address) {
                continue;  // it is analysed as if nothing was known of it
            }
            ghidra::Funcdata& callee = impl_->function(c.address);
            ghidra::FuncProto& prototype = callee.getFuncProto();
            if (c.parameters) {
                impl_->expect(callee, *c.parameters);
            }
            impl_->expect_kept(prototype, c.kept);
            prototype.setNoReturn(c.returns == false);
            if (c.returns == true) {
                m.translator().returning.insert(c.address);
                m.translator().returning.insert(c.called_from.begin(), c.called_from.end());
            }
            for (const uint32_t from : c.called_from) {
                f.getOverride().insertDeindirect(impl_->at(from), impl_->at(c.address));
            }
        }
        m.fetched().clear();
        m.translator().tails.clear();
        m.translator().within = address;
        m.unnamed_tables.clear();
        m.goes_to.clear();
        impl_->analyse(f, extent == Extent::Calls ? Machine::kFlow : Machine::kAll);
        std::set<Reference> references = impl_->called_through_constants(f);
        if (extent == Extent::Calls) {
            Function out;
            for (int k = 0; k < f.numCalls(); k++) {
                add_call(*f.getCallSpecs(k), references);
            }
            add_code(m.fetched(), m.translator().tails, references, out);
            out.flow = flow_of(f, m.fetched(), address, references);
            std::erase_if(references, [](const Reference& r) { return r.kind != Reference::Kind::Call; });
            out.references.assign(references.begin(), references.end());
            if (!references.empty()) {
                return out;
            }
            m.clearAnalysis(&f);
            impl_->analyse(f);
        }
        references.clear();
        if (impl_->add_functions(f)) {
            m.clearAnalysis(&f);
            impl_->analyse(f);
        }
        if (impl_->add_pointed_to(f)) {
            m.clearAnalysis(&f);
            impl_->analyse(f);
        }
        impl_->check_overlap_warning(f);
        Function out;
        impl_->name_locals(f, address, out);
        out.parameters = impl_->parameters(f.getFuncProto());
        out.kept = impl_->kept();

        std::set<uint32_t> constants = m.goes_to;
        Places places;
        for (auto it = f.beginOpAlive(); it != f.endOpAlive(); ++it) {
            add_references(f, **it, m.getDefaultCodeSpace(), places, references);
            for (int k = 0; k < (*it)->numInput(); k++) {
                const ghidra::Varnode& v = *(*it)->getIn(k);
                if (v.isConstant() && v.getSize() == impl_->language.pointer_size) {
                    constants.insert(uint32_t(v.getOffset()));
                }
            }
        }
        out.constants.assign(constants.begin(), constants.end());
        add_code(m.fetched(), m.translator().tails, references, out);
        out.flow = flow_of(f, m.fetched(), address, references);
        by_instruction(m.fetched(), references);
        out.references.assign(references.begin(), references.end());
        for (auto it = m.commentdb->beginComment(f.getAddress()); it != m.commentdb->endComment(f.getAddress()); ++it) {
            if (((*it)->getType() & (ghidra::Comment::warning | ghidra::Comment::warningheader)) != 0 &&
                !says_nothing((*it)->getText())) {
                out.warnings.push_back((*it)->getText());
            }
        }

        if (extent != Extent::All) {
            return out;
        }
        impl_->locals(f, out);
        std::ostringstream os;
        m.print->setOutputStream(&os);
        impl_->lines->start();
        {
            const std::scoped_lock lock(shared_state);
            m.print->docFunction(&f);
        }
        out.c = os.str();
        if (std::ranges::count(out.c, '\n') + 1 == ptrdiff_t(impl_->lines->lines())) {
            out.statements = statements(f, m.fetched(), impl_->lines->tokens());
        } else {
            SPDLOG_WARN("decompiler: {:X} has line breaks inside a token: no line of it can be found", address);
        }
        return out;
    });
}

}  // namespace sim::decompile
