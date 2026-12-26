// A firmware's C, for the debugger: which instructions are which line, where each variable is while they run, and the
// types to read them by. `sim study BOARD symbols` writes it, in the file with the names; the C is a decompiler's, so
// that is where a firmware without its source gets it from.
//
// A name here is C's: state.fan.target, readings[3], history->sum, *previous. A local variable of the function at the
// pc goes before a global one of the same name.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace sim::common {

class DebugTarget;

class Source {
   public:
    struct Span {  // both ends included
        uint64_t first = 0;
        uint64_t last = 0;
    };
    struct Statement {
        Span code;
        uint32_t line = 0;  // from 1
        bool start = true;  // a place to stop for the line
    };
    // Where a variable is before any of these instructions: registers, the low part first, or that far from a register.
    struct Holder {
        std::vector<Span> code;
        std::vector<std::string> registers;
        std::string stack;
        int64_t offset = 0;
    };
    struct Variable {
        std::string name;
        std::string type;
        bool parameter = false;
        std::vector<Holder> holders;
    };
    struct Function {
        uint64_t address = 0;
        std::string name;
        std::vector<Span> code;
        std::vector<std::string> lines;
        std::vector<Statement> statements;  // in the order of the code
        std::vector<Variable> variables;
    };
    struct Place {
        const Function* function = nullptr;
        const Statement* statement = nullptr;
    };

    // Throws std::runtime_error, naming the file. Without functions in it, it is empty().
    static Source load(const std::string& path);

    bool empty() const { return functions_.empty(); }
    const std::string& firmware() const { return firmware_; }  // a hash of its code
    size_t size() const { return functions_.size(); }

    const Function* find(std::string_view name) const;
    std::optional<Place> place(uint64_t pc) const;
    const Function* function_at(uint64_t pc) const;
    // "name:12", "name" where no line has code of its own (an empty loop), or ""
    std::string where(uint64_t pc) const;
    // Of what begins there, or ""
    std::string name_of(uint64_t address) const;
    // Whether that is a name of one of its variables, or of a part of one
    static bool has_variable(const Function& function, const std::string& name);
    // Where to stop for a line, or for the next one that code belongs to: its number is put in `line`. None at the end.
    std::vector<uint64_t> stops(const Function& function, uint32_t& line) const;

    // ---- values
    enum class Kind : uint8_t { Unknown, Void, Bool, Signed, Unsigned, Float, Enum, Pointer, Array, Struct, Union, Code };
    struct Member {
        std::string name;
        std::string type;
        uint32_t offset = 0;
    };
    struct Type {
        Kind kind = Kind::Unknown;
        uint32_t size = 0;
        std::string of;
        uint32_t count = 0;
        std::vector<Member> members;
        std::vector<std::pair<std::string, uint64_t>> values;
    };
    struct Value {
        std::string type;
        std::optional<uint64_t> address;  // none: `bytes` came out of registers
        std::vector<uint8_t> bytes;
    };
    // What a name stands for now. Nothing if it is no name of this, or, with `error` set, if it cannot be read here.
    std::optional<Value> evaluate(DebugTarget& target, const std::string& name, std::string& error) const;
    // As a number, if it is one.
    std::optional<double> number(const DebugTarget& target, const Value& value) const;
    // As C would write it: enums by name, structs as objects.
    nlohmann::json show(DebugTarget& target, const Value& value) const;
    // The bytes of a number of that type; none if it does not fit or the type is not a number's.
    std::optional<std::vector<uint8_t>> bytes_of(const DebugTarget& target, const std::string& type, double number) const;
    // The function's at the pc, each with its value or why there is none
    nlohmann::json variables(DebugTarget& target) const;

   private:
    struct Data {
        uint64_t address = 0;
        std::string type;
    };
    const Type* type(const std::string& name) const;
    std::optional<Value> local(DebugTarget& target, const Function& function, const Variable& v, std::string& error) const;
    nlohmann::json show(DebugTarget& target, const std::string& type, const uint8_t* bytes, size_t& left) const;

    std::string firmware_;
    std::map<uint64_t, Function> functions_;
    // by their first instruction:
    std::map<uint64_t, std::pair<const Function*, size_t>> statements_;
    std::map<uint64_t, std::pair<const Function*, uint64_t>> code_;  // and its last
    std::map<std::string, Data, std::less<>> data_;
    std::map<std::string, Type, std::less<>> types_;
};

}  // namespace sim::common
