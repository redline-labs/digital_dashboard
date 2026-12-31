// Ghidra's decompiler, over a core's own definition of its instructions: C from a program's code.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/pcode.h"
#include "decompile/language.h"

namespace sim::decompile {

// A program and the core it is for.
class Program {
   public:
    virtual ~Program() = default;

    virtual const Language& language() const = 0;
    // The program's bytes, for constants: false where there are none.
    virtual bool read(uint32_t address, std::span<uint8_t> out) const = 0;
    struct Instruction {
        uint32_t length = 0;  // in bytes; 0: there is none
        std::string text;
        std::optional<pcode::Block> meaning;  // none: what it does has not been described
    };
    // Asked for in the order the code flows, so that an instruction that changes what the next ones mean comes first.
    virtual Instruction instruction(uint32_t address) = 0;
    // Another of the same program, for another thread.
    virtual std::unique_ptr<Program> clone() const = 0;

    // For a core whose pointers to code say more than where it is: which instruction set it is in. What is asked for
    // from now on is of the function that `pointer` is to; its address.
    virtual uint32_t enter(uint32_t pointer) { return pointer; }
    // The address of what else such a pointer is to, and a pointer to what the function was seen to lead to.
    virtual uint32_t code_at(uint32_t pointer) { return pointer; }
    virtual uint32_t pointer_to(uint32_t address) const { return address; }

    // Which of the language's conventions the function there has, by its code. A prototype that names none has this one.
    // The P-code of a call has to push what that convention says.
    virtual size_t convention_of(uint32_t /*function*/) { return 0; }
};

// A function that another one calls, and what was found out about it, if anything was.
struct Callee {
    uint32_t address = 0;
    // What it takes, as Function::parameters has it, unless it has a prototype: an argument that a caller only hands on
    // is not to be seen in its own code.
    std::optional<std::vector<std::string>> parameters{};
    // Registers that it and all it calls leave alone, though the convention lets them change: a compiler that knew this
    // has its callers count on it.
    std::vector<std::string> kept{};
    // Whether it does, if that is known: what is behind a call of one that does not is not the caller's.
    std::optional<bool> returns{};
    // The instructions that are known to call it, those that do through a constant above all: to find that out takes an
    // analysis of its own.
    std::vector<uint32_t> called_from{};
    bool operator==(const Callee&) const = default;
};

// Something a function does to an address: `from` is the instruction.
struct Reference {
    enum class Kind : uint8_t { Call, Read, Write, Address };
    Kind kind{};
    uint32_t from = 0;
    uint32_t to = 0;
    auto operator<=>(const Reference&) const = default;
};

// Some of the code of a line of the C: the instructions up to one that completes what it says.
struct Statement {
    uint32_t line = 0;  // from 1
    Range code{};
    bool start = true;  // not if only more of the same line comes before it: the "b" of "a && b"
};

// Where a variable is while the program is about to run one of these instructions: in registers, the low part first, or
// that far from what the stack pointer holds then.
struct Holder {
    std::vector<Range> code;
    std::vector<std::string> registers;
    std::string stack;
    int32_t offset = 0;
};

struct Local {
    std::string name;
    std::string type;
    // Where the decompiler keeps it, which finds it again later: "register:8@C00210:2" (space, offset, the instruction
    // that sets it, size), "stack:FFFA:2", or for one without storage "hash:1F00000012AB@C00210:2".
    std::string place;
    bool parameter = false;  // named and typed by the prototype
    // Empty where nothing holds it as it is written. One in the stack is there before it was given a value, too.
    std::vector<Holder> holders;
};

// The ways through a function, as far as they are calls: whether it comes back depends on whether those do.
struct Flow {
    static constexpr uint32_t kEnd = 0xFFFFFFFF;      // it comes back
    static constexpr uint32_t kNowhere = 0xFFFFFFFE;  // it goes on for ever
    struct Step {
        uint32_t call = 0;  // none
        // Steps, after that; either of them, where there are two
        uint32_t next = kNowhere;
        uint32_t other = kNowhere;
        bool operator==(const Step&) const = default;
    };
    uint32_t start = kEnd;
    std::vector<Step> steps;  // none if it does not depend on them
    bool operator==(const Flow&) const = default;
};
// If those in `never` do not.
bool comes_back(const Flow& flow, const std::set<uint32_t>& never = {});

struct Function {
    std::string c;
    std::vector<Local> locals;
    std::vector<Reference> references;   // in order, each once
    std::vector<Range> code;             // its instructions, in order
    std::vector<Statement> statements;   // in the order of the code
    std::vector<std::string> parameters;  // their types, as a Callee has them
    // Registers that a call may change by the convention, and that no instruction here does (the calls' own are not looked
    // at). Empty if it calls through a pointer.
    std::vector<std::string> kept;
    Flow flow;
    std::vector<std::string> warnings;   // the decompiler's own
    std::vector<uint32_t> jumps;         // where its code jumps to, but for those to expect_functions
    std::vector<uint32_t> tails;         // what it is said to call for no more than a jump to one of expect_functions
    // Numbers as wide as a pointer, each once: one is an address after all if something is declared there. And where
    // the code goes in memory, even if nothing comes of it.
    std::vector<uint32_t> constants;
    std::vector<std::string> not_found;  // places given to name_local that are not there now
};

// A type, as far as its own definition says; what it is made of, by name.
struct Type {
    enum class Kind : uint8_t { Unknown, Void, Bool, Signed, Unsigned, Float, Enum, Pointer, Array, Struct, Union, Code };
    struct Member {
        std::string name;
        std::string type;
        uint32_t offset = 0;
    };
    Kind kind = Kind::Unknown;
    uint32_t size = 0;
    std::string of;     // Pointer, Array
    uint32_t count = 0;  // Array
    std::vector<Member> members;
    std::vector<std::pair<std::string, uint64_t>> values;  // Enum
};

// What is known of the program is said first (types before what uses them), then functions are decompiled. Every call
// throws std::runtime_error, saying why, when it cannot do what it is asked. One thread at a time,
// but several can each have their own, of a program of their own.
class Decompiler {
   public:
    explicit Decompiler(Program& program);
    ~Decompiler();
    Decompiler(const Decompiler&) = delete;
    Decompiler& operator=(const Decompiler&) = delete;

    // Structs, unions, enums and typedefs in C, one in each, by the name it defines; in any order. They may
    // point to themselves and to each other.
    void add_types(std::vector<std::pair<std::string, std::string>> definitions);

    // Either may be empty. The prototype is C, and may say a convention: "library float f(float a, float b)". The name
    // in it does not count. With "inline" before it, the function's code stands in place of a call of it, which has to
    // have one way through it: decompiling one that calls it throws otherwise.
    void declare_function(uint32_t address, const std::string& name, const std::string& prototype = "");
    // Where functions start: a jump there from another one is a call, and the end of the function that jumps. Instead
    // of what was said before.
    void expect_functions(std::shared_ptr<const std::set<uint32_t>> at);
    // `type` is C ("uint16_t[12]"); empty: a word of which nothing is known.
    void declare_data(uint32_t address, const std::string& name, const std::string& type);
    // Its size in bytes, for a type as declare_data takes it.
    uint32_t size_of(const std::string& type);
    // Names in it are as this takes them. One it could not take is given as so many "undefined" bytes.
    Type describe(const std::string& type);
    // Interrupts or the hardware change it. Before the data there is declared.
    void declare_volatile(Range range);

    // At the head of the function if `at` is its address.
    void comment(uint32_t function, uint32_t at, const std::string& text);
    // Where a jump goes whose table the decompiler cannot find.
    void override_switch(uint32_t function, uint32_t at, const std::vector<uint32_t>& targets);
    // `place` as in Local. Either name or type may be empty.
    void name_local(uint32_t function, const std::string& place, const std::string& name, const std::string& type);

    // The function that `pointer` is to (Program::enter). It depends on nothing but what was declared and what is given
    // here, not on what was decompiled before. It takes longer where `callees` lacks one that is called through a
    // constant.
    enum class Extent : uint8_t {
        All,
        NoText,  // all but the C, its statements and its variables
        // In a fraction of the time: the calls and jumps. Of a function without a call to a known address, as NoText.
        Calls,
    };
    Function decompile(uint32_t pointer, const std::vector<Callee>& callees = {}, Extent extent = Extent::All);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::decompile
