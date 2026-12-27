// Which instructions are which line of the C, and where its variables are: what a debugger needs beside the text.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "fetched.h"
#include "funcdata.hh"
#include "prettyprint.hh"

namespace sim::decompile {

// The last stage of printing: the text as it comes, and the operations each line of it is of.
class LineRecorder : public ghidra::EmitNoMarkup {
   public:
    struct Token {
        uint32_t line;  // from 1
        const ghidra::PcodeOp* op;
    };
    void start() {
        line_ = 1;
        tokens_.clear();
    }
    uint32_t lines() const { return line_; }
    const std::vector<Token>& tokens() const { return tokens_; }

    void tagLine() override;
    void tagLine(ghidra::int4 indent) override;
    void tagVariable(const std::string& name, syntax_highlight color, const ghidra::Varnode* v, const ghidra::PcodeOp* op) override;
    void tagOp(const std::string& name, syntax_highlight color, const ghidra::PcodeOp* op) override;
    void tagFuncName(const std::string& name, syntax_highlight color, const ghidra::Funcdata* f, const ghidra::PcodeOp* op) override;
    void tagField(const std::string& name, syntax_highlight color, const ghidra::Datatype* type, ghidra::int4 offset,
                  const ghidra::PcodeOp* op) override;

   private:
    void add(const ghidra::PcodeOp* op) {
        if (op != nullptr) {
            tokens_.push_back({line_, op});
        }
    }
    uint32_t line_ = 1;
    std::vector<Token> tokens_;
};

// Both of a function that was just analysed; the first after it was printed.
std::vector<Statement> statements(ghidra::Funcdata& f, const Code& code, const std::vector<LineRecorder::Token>& tokens);
// Of each variable.
std::vector<std::vector<Holder>> holders(ghidra::Funcdata& f, const Code& code,
                                         std::span<const ghidra::Symbol* const> variables, const Language& language);

}  // namespace sim::decompile
