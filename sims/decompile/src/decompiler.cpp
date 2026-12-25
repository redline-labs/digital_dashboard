#include "decompile/decompiler.h"

#include <initializer_list>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <spdlog/spdlog.h>

#include "architecture.hh"
#include "capability.hh"
#include "funcdata.hh"
#include "loadimage.hh"
#include "pcodeinject.hh"
#include "translate.hh"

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
    auto* const s = child(spec.get(), "segmentop", {{"space", kRam}, {"userop", str(l.segment)}, {"farpointer", "yes"}});
    auto* const body = child(s, "pcode");  // (its body is Expansion's)
    child(body, "input", {{"name", "page"}, {"size", "2"}});
    child(body, "input", {{"name", "offset"}, {"size", "2"}});
    child(body, "output", {{"name", "address"}, {"size", "4"}});
    return spec;
}

std::unique_ptr<ghidra::Element> compiler_spec(const Language& l) {
    auto spec = root("compiler_spec");
    auto* const data = child(spec.get(), "data_organization");
    constexpr std::array<std::pair<const char*, int>, 12> kSizes{{{"absolute_max_alignment", 0}, {"machine_alignment", 2},
        {"default_alignment", 1}, {"default_pointer_alignment", 2}, {"pointer_size", 4}, {"short_size", 2},
        {"integer_size", 2}, {"long_size", 4}, {"long_long_size", 8}, {"float_size", 4}, {"double_size", 4},
        {"long_double_size", 8}}};
    for (const auto& [name, size] : kSizes) {
        child(data, name, {{"value", std::to_string(size)}});
    }
    auto* const alignments = child(data, "size_alignment_map");
    for (const int size : {1, 2, 4, 8}) {
        child(alignments, "entry", {{"size", std::to_string(size)}, {"alignment", size == 1 ? "1" : "2"}});
    }

    child(child(spec.get(), "global"), "range", {{"space", kRam}});
    child(spec.get(), "stackpointer", {{"register", str(l.stack_pointer)}, {"space", kRam}, {"growth", "negative"}});
    child(spec.get(), "spacebase", {{"name", "sysstack"}, {"register", str(l.system_stack)}, {"space", kRam}});
    register_child(child(spec.get(), "returnaddress"), l.return_address);

    auto* const convention = child(child(spec.get(), "default_proto"), "prototype",
                                   {{"name", "standard"}, {"extrapop", "0"}, {"stackshift", "0"}});
    const auto word = [](ghidra::Element* list, std::string_view name) {
        register_child(child(list, "pentry", {{"minsize", "1"}, {"maxsize", "2"}}), name);
    };
    const auto pair = [](ghidra::Element* list, const RegisterPair& p) {
        child(child(list, "pentry", {{"minsize", "3"}, {"maxsize", "4"}}), "addr",
              {{"space", "join"}, {"piece1", str(p.high)}, {"piece2", str(p.low)}});
    };
    auto* const input = child(convention, "input");
    for (const std::string_view name : l.arguments) {
        word(input, name);
    }
    for (const RegisterPair& p : l.long_arguments) {
        pair(input, p);
    }
    child(child(input, "pentry", {{"minsize", "1"}, {"maxsize", "500"}, {"align", "2"}}), "addr",
          {{"offset", "0"}, {"space", "stack"}});
    auto* const output = child(convention, "output");
    word(output, l.result);
    pair(output, l.long_result);
    auto* const unaffected = child(convention, "unaffected");
    for (const std::string_view name : l.preserved) {
        register_child(unaffected, name);
    }
    auto* const killed = child(convention, "killedbycall");
    for (const std::string_view name : l.clobbered) {
        register_child(killed, name);
    }
    return spec;
}

// ---------------------------------------------------------------------------------- the program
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
        std::array<ghidra::VarnodeData, 4> in;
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
        setBigEndian(false);
        alignment = l.alignment;
        insertSpace(new ghidra::ConstantSpace(this, this));
        insertSpace(new ghidra::OtherSpace(this, this, ghidra::OtherSpace::INDEX));
        insertSpace(new ghidra::UniqueSpace(this, this, numSpaces(), 0));
        // a delay of one: registers are resolved before memory
        insertSpace(new AddrSpace(this, this, ghidra::IPTR_PROCESSOR, kRam, false, 4, 1, numSpaces(),
                                  AddrSpace::hasphysical, 1, 1));
        setDefaultCodeSpace(getSpaceByName(kRam)->getIndex());
        insertSpace(new AddrSpace(this, this, ghidra::IPTR_PROCESSOR, kRegister, false, 2, 1, numSpaces(),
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
        const Program::Instruction in = fetch(at);
        if (!in.meaning) {
            throw ghidra::UnimplError("not described: " + in.text, ghidra::int4(in.length));
        }
        ghidra::AddrSpace* const ram = getDefaultCodeSpace();
        ghidra::AddrSpace* const registers = getSpaceByName(kRegister);
        emit(*in.meaning, to, at, getConstantSpace(), ram, [&](const pcode::Varnode& v) {
            switch (v.space) {
                case pcode::Space::Const: return in_space(getConstantSpace(), v.offset, v.size);
                case pcode::Space::Ram: return in_space(ram, v.offset, v.size);
                case pcode::Space::Register: return in_space(registers, v.offset, v.size);
                case pcode::Space::Unique: return in_space(getUniqueSpace(), v.offset, v.size);
            }
            throw ghidra::LowlevelError("a varnode in no space");
        });
        return ghidra::int4(in.length);
    }
    ghidra::int4 printAssembly(ghidra::AssemblyEmit& to, const ghidra::Address& at) const override {
        const Program::Instruction in = fetch(at);
        const size_t space = in.text.find(' ');
        to.dump(at, in.text.substr(0, space), space == std::string::npos ? "" : in.text.substr(space + 1));
        return ghidra::int4(in.length);
    }

   private:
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

// ---------------------------------------------------------------------------------- all of it
class Machine : public ghidra::Architecture {
   public:
    explicit Machine(Program& program) : program_(program) { archid = str(program.language().name); }

    void printWarning(const std::string& message) const override { SPDLOG_WARN("decompiler: {}", message); }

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

struct Decompiler::Impl {
    explicit Impl(Program& program) : machine(program) {
        processor = processor_spec(program.language());
        compiler = compiler_spec(program.language());
        ghidra::DocumentStorage store;
        store.registerTag(processor.get());
        store.registerTag(compiler.get());
        machine.init(store);
        machine.setPrintLanguage("c-language");
    }
    ghidra::Address at(uint32_t address) const { return {machine.getDefaultCodeSpace(), address}; }
    ghidra::Funcdata* function(uint32_t address, const std::string& name) {
        ghidra::Scope* const scope = machine.symboltab->getGlobalScope();
        if (ghidra::Funcdata* const known = scope->findFunction(at(address))) {
            return known;
        }
        return scope->addFunction(at(address), name)->getFunction();
    }

    std::unique_ptr<ghidra::Element> processor;
    std::unique_ptr<ghidra::Element> compiler;
    Machine machine;
};

Decompiler::Decompiler(Program& program) {
    initialize_library();
    guarded("setting up the decompiler", [&] { impl_ = std::make_unique<Impl>(program); });
}
Decompiler::~Decompiler() = default;

void Decompiler::name_function(uint32_t address, const std::string& name) {
    guarded("naming a function", [&] { impl_->function(address, name); });
}

std::string Decompiler::decompile(uint32_t address) {
    return guarded("decompiling", [&] {
        Machine& m = impl_->machine;
        std::string name;
        m.nameFunction(impl_->at(address), name);
        ghidra::Funcdata* const f = impl_->function(address, name);
        if (f->isProcStarted()) {
            m.clearAnalysis(f);
        }
        ghidra::Action* const action = m.allacts.getCurrent();
        action->reset(*f);
        if (action->perform(*f) < 0) {
            throw std::runtime_error("decompiling: it stopped half way");
        }
        std::ostringstream os;
        m.print->setOutputStream(&os);
        m.print->docFunction(f);
        return os.str();
    });
}

}  // namespace sim::decompile
