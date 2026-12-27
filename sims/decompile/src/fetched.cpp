#include "fetched.h"

#include <algorithm>
#include <utility>

namespace sim::decompile {

namespace {
std::optional<Fetched::Turn> turn_of(const pcode::Op& op, uint32_t at) {
    using Kind = Fetched::Turn::Kind;
    using pcode::OpCode;
    const pcode::Varnode& to = op.in[0];
    if (op.code == OpCode::Branch || op.code == OpCode::CBranch) {
        const bool inside = to.space != pcode::Space::Ram;
        return Fetched::Turn{at, inside ? Kind::Skip : Kind::Jump, inside ? at + to.offset : to.offset,
                             op.code == OpCode::CBranch};
    }
    if (op.code == OpCode::Call) {
        return Fetched::Turn{at, Kind::Call, to.offset, false};
    }
    if (op.code == OpCode::CallInd || op.code == OpCode::BranchInd || op.code == OpCode::Return) {
        return Fetched::Turn{at, op.code == OpCode::CallInd     ? Kind::CallPointer
                                 : op.code == OpCode::BranchInd ? Kind::JumpPointer
                                                                : Kind::Return, 0, false};
    }
    return std::nullopt;
}
}  // namespace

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
        if (const auto turn = turn_of(op, uint32_t(&op - meaning.ops().data()))) {
            out.turns.push_back(*turn);
        }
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

namespace {
class FlowOf {
   public:
    FlowOf(const Code& code, const std::map<uint32_t, std::vector<uint32_t>>& tables,
           const std::map<uint32_t, uint32_t>& through)
        : code_(code), tables_(tables), through_(through) {}

    Flow from(uint32_t entry) {
        Flow out;
        out.start = step(entry, 0);
        while (!pending_.empty()) {
            const auto [at, turn, k] = pending_.back();
            pending_.pop_back();
            const uint32_t behind = turn->at + 1;
            switch (turn->kind) {
                case Fetched::Turn::Kind::Skip:
                    set(k, 0, step(at, turn->to), step(at, behind));
                    break;
                case Fetched::Turn::Kind::Jump:
                    set(k, 0, step(turn->to, 0), step(at, behind));
                    break;
                case Fetched::Turn::Kind::Call:
                    set(k, turn->to, step(at, behind));
                    break;
                case Fetched::Turn::Kind::CallPointer:
                    set(k, through_.at(at), step(at, behind));
                    break;
                case Fetched::Turn::Kind::JumpPointer: {
                    uint32_t last = k;
                    for (const uint32_t to : tables_.at(at)) {
                        const uint32_t more = add();
                        set(last, 0, step(to, 0), more);
                        last = more;
                    }
                    break;
                }
                case Fetched::Turn::Kind::Return: break;  // is no step
            }
        }
        out.steps = std::move(steps_);
        std::set<uint32_t> calls;
        for (const Flow::Step& s : out.steps) {
            calls.insert(s.call);
        }
        calls.erase(0);
        const bool may = comes_back(out);
        if (!may || comes_back(out, calls)) {
            return {.start = may ? Flow::kEnd : Flow::kNowhere, .steps = {}};
        }
        return out;
    }

   private:
    uint32_t add() {
        steps_.emplace_back();
        return uint32_t(steps_.size() - 1);
    }
    void set(uint32_t k, uint32_t call, uint32_t next, uint32_t other = Flow::kNowhere) {
        steps_[k] = {call, next, other};
    }
    // The first that is come to from an operation of an instruction
    uint32_t step(uint32_t at, uint32_t operation) {
        for (size_t moves = 0; moves < 4 * code_.size() + 16; moves++) {
            const auto in = code_.find(at);
            if (in == code_.end() || in->second.unknown) {
                return Flow::kEnd;  // for all that is known
            }
            const auto turn = std::ranges::lower_bound(in->second.turns, operation, {}, &Fetched::Turn::at);
            if (turn == in->second.turns.end()) {
                at += in->second.length;
                operation = 0;
                continue;
            }
            using Kind = Fetched::Turn::Kind;
            if (turn->kind == Kind::Return || (turn->kind == Kind::JumpPointer && !tables_.contains(at))) {
                return Flow::kEnd;
            }
            if (turn->kind == Kind::CallPointer && !through_.contains(at)) {
                operation = turn->at + 1;
            } else if (turn->kind == Kind::Skip && !turn->maybe) {
                operation = turn->to;
            } else if (turn->kind == Kind::Jump && !turn->maybe) {
                at = turn->to;
                operation = 0;
            } else {
                const auto [known, is_new] = by_place_.try_emplace({at, turn->at}, uint32_t(steps_.size()));
                if (is_new) {
                    pending_.push_back({at, &*turn, add()});
                }
                return known->second;
            }
        }
        return Flow::kNowhere;  // round and round
    }

    struct Pending {
        uint32_t at;
        const Fetched::Turn* turn;
        uint32_t step;
    };
    const Code& code_;
    const std::map<uint32_t, std::vector<uint32_t>>& tables_;
    const std::map<uint32_t, uint32_t>& through_;
    std::vector<Flow::Step> steps_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> by_place_;
    std::vector<Pending> pending_;
};
}  // namespace

Flow flow_of(const Code& code, uint32_t entry, const std::map<uint32_t, std::vector<uint32_t>>& tables,
             const std::map<uint32_t, uint32_t>& through) {
    return FlowOf(code, tables, through).from(entry);
}

bool comes_back(const Flow& flow, const std::set<uint32_t>& never) {
    std::vector<char> seen(flow.steps.size());
    std::vector<uint32_t> pending{flow.start};
    while (!pending.empty()) {
        const uint32_t k = pending.back();
        pending.pop_back();
        if (k == Flow::kEnd) {
            return true;
        }
        if (k == Flow::kNowhere || std::exchange(seen[k], 1) != 0) {
            continue;
        }
        const Flow::Step& s = flow.steps[k];
        if (s.call == 0 || !never.contains(s.call)) {
            pending.push_back(s.next);
            pending.push_back(s.other);
        }
    }
    return false;
}

}  // namespace sim::decompile
