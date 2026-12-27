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

struct Function {
    std::string c;
    std::vector<Local> locals;
    std::vector<Reference> references;   // in order, each once
    std::vector<Range> code;             // its instructions, in order
    std::vector<Statement> statements;   // in the order of the code
    std::vector<std::string> parameters;  // their types, as expect_parameters takes them
    // Registers that a call may change by the convention, and that no instruction here does (the calls' own are not looked
    // at). Empty if it calls through a pointer.
    std::vector<std::string> kept;
    std::vector<std::string> warnings;   // the decompiler's own
    std::vector<uint32_t> jumps;         // where its code jumps to, but for those to expect_functions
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
// throws std::runtime_error, saying why, when it cannot do what it is asked. One thread at a time.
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
    // in it does not count.
    void declare_function(uint32_t address, const std::string& name, const std::string& prototype = "");
    // What a function without a prototype was found to take, for the C of those that call it: an argument that a caller
    // only hands on is not to be seen in its own code. The function itself is still analysed as if nothing was known.
    void expect_parameters(uint32_t address, const std::vector<std::string>& types);
    // Where functions start: a jump there from another one is a call, and the end of the function that jumps. Instead
    // of what was said before.
    void expect_functions(std::set<uint32_t> at);
    // Registers that the function and all it calls leave alone, though the convention lets them change: a compiler that
    // knew this has its callers count on it. Also only for those.
    void expect_kept(uint32_t address, const std::vector<std::string>& registers);
    // `type` is C ("uint16_t[12]"); empty: a word of which nothing is known.
    void declare_data(uint32_t address, const std::string& name, const std::string& type);
    // Its size in bytes, for a type as declare_data takes it.
    uint32_t size_of(const std::string& type);
    // Names in it are as this takes them. One it could not take is given as the "undefined" of its size.
    Type describe(const std::string& type);
    // Interrupts or the hardware change it. Before the data there is declared.
    void declare_volatile(Range range);

    // At the head of the function if `at` is its address.
    void comment(uint32_t function, uint32_t at, const std::string& text);
    // Where a jump goes whose table the decompiler cannot find.
    void override_switch(uint32_t function, uint32_t at, const std::vector<uint32_t>& targets);
    // `place` as in Local. Either name or type may be empty.
    void name_local(uint32_t function, const std::string& place, const std::string& name, const std::string& type);

    // The function at `address`.
    Function decompile(uint32_t address);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::decompile
