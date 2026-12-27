#include "fetched.h"

#include <algorithm>
#include <utility>

namespace sim::decompile {

Fetched fetched_from(uint32_t length, const pcode::Block& meaning, const Fetched::Bytes& stack, int32_t pushed_by_call) {
    using pcode::OpCode;
    using pcode::Space;
    Fetched out;
    out.length = length;
    // which values are the stack pointer's old one, and how much more
    std::vector<std::pair<pcode::Varnode, int32_t>> known;
    const auto size = uint8_t(stack.last - stack.first + 1);
    known.push_back({{Space::Register, size, stack.first}, 0});
    out.moves_stack = 0;
    const auto more = [&known](const pcode::Varnode& v) -> std::optional<int32_t> {
        const auto it = std::ranges::find(known, v, &std::pair<pcode::Varnode, int32_t>::first);
        return it != known.end() ? std::optional(it->second) : std::nullopt;
    };
    const auto origin = [&out](Space space, uint32_t at) {
        const auto& all = space == Space::Register ? out.after : out.temporaries;
        const auto it = all.find(at);
        return it != all.end() ? it->second
                               : Fetched::Origin{space == Space::Register ? Fetched::Origin::Kind::Before
                                                                          : Fetched::Origin::Kind::Temporary, at};
    };
    bool skips = false;  // part of itself, on a condition
    for (const pcode::Op& op : meaning.ops()) {
        const bool to_a_place = op.code == OpCode::Branch || op.code == OpCode::CBranch || op.code == OpCode::Call;
        for (size_t k = to_a_place ? 1 : 0; k < op.inputs; k++) {
            if (op.in.at(k).space == Space::Ram) {
                out.accesses.push_back({Reference::Kind::Read, op.in.at(k).offset, op.in.at(k).size});
            }
        }
        if (op.code == OpCode::Branch || op.code == OpCode::CBranch) {
            if (op.in[0].space == Space::Ram) {
                out.jumps.push_back(op.in[0].offset);
            } else {
                skips = true;
            }
        }
        if (op.code == OpCode::Call) {
            out.calls_to = op.in[0].offset;
        }
        out.calls |= op.code == OpCode::Call || op.code == OpCode::CallInd;
        out.calls_a_pointer |= op.code == OpCode::CallInd;
        if (op.code == OpCode::Return || op.code == OpCode::BranchInd ||
            (op.code == OpCode::Branch && op.in[0].space == Space::Ram)) {
            out.goes_on = false;
        }
        if (op.out.size == 0) {
            continue;
        }
        if (op.out.space == Space::Ram) {
            out.accesses.push_back({Reference::Kind::Write, op.out.offset, op.out.size});
        }
        if (op.out.space == Space::Register || op.out.space == Space::Unique) {
            const bool to_register = op.out.space == Space::Register;
            const bool copies = op.code == OpCode::Copy && (op.in[0].space == Space::Register || op.in[0].space == Space::Unique);
            std::vector<Fetched::Origin> from;  // (all of it read before any is written)
            for (uint32_t k = 0; k < op.out.size; k++) {
                from.push_back(copies ? origin(op.in[0].space, op.in[0].offset + k)
                                      : Fetched::Origin{to_register ? Fetched::Origin::Kind::Made
                                                                    : Fetched::Origin::Kind::Temporary, op.out.offset + k});
            }
            for (uint32_t k = 0; k < op.out.size; k++) {
                (to_register ? out.after : out.temporaries)[op.out.offset + k] = from[k];
            }
        }
        std::optional<int32_t> value;
        if (op.code == OpCode::Copy) {
            value = more(op.in[0]);
        } else if ((op.code == OpCode::IntAdd || op.code == OpCode::IntSub) && op.in[1].is_const() && op.in[1].size == size) {
            const uint32_t sign = 1u << (8 * size - 1);
            const auto constant = int32_t((op.in[1].offset ^ sign) - sign);
            if (const auto from = more(op.in[0])) {
                value = op.code == OpCode::IntAdd ? *from + constant : *from - constant;
            }
        }
        std::erase_if(known, [&op](const auto& k) { return k.first == op.out; });
        if (value) {
            known.emplace_back(op.out, *value);
        }
        if (op.out.space == Space::Register) {
            const Fetched::Bytes changed{op.out.offset, op.out.offset + op.out.size - 1u};
            out.registers.push_back(changed);
            if (changed.overlaps(stack)) {
                out.moves_stack = value;
            }
        }
    }
    if (out.calls && out.moves_stack) {
        *out.moves_stack += pushed_by_call;
    }
    if (skips) {
        out.goes_on = true;
        out.temporaries.clear();
        for (auto& [at, from] : out.after) {
            from = {Fetched::Origin::Kind::Made, at};
        }
        if (out.moves_stack != 0) {
            out.moves_stack.reset();
        }
    }
    return out;
}

}  // namespace sim::decompile
