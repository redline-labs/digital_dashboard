// The translated blocks: installing them, finding them, linking them to one another and dropping them.
#include <algorithm>
#include <cstring>

#include "armv7/jit.h"
#include "common/jit/jit_error.h"
#include "jit/backend.h"

namespace sim::armv7::jit {

namespace {

// What the table holds where nothing is translated: a key no pc has (an ARM one is a multiple of 4).
ChainEntry g_nothing{.key = 2};

}  // namespace

std::byte* install(sim::jit::CodeMemory& memory, asmjit::CodeHolder& code) {
    if (code.flatten() != asmjit::Error::kOk || code.resolve_cross_section_fixups() != asmjit::Error::kOk) {
        throw sim::jit::JitError("armv7 jit: asmjit flatten failed");
    }
    sim::jit::CodeMemory::WritableScope scope = memory.make_writable();
    auto span = scope.allocate(code.code_size());
    if (!span) {
        return nullptr;
    }
    std::byte* runs_at = memory.executable_address(span->data());
    if (code.relocate_to_base(uint64_t(reinterpret_cast<uintptr_t>(runs_at))) != asmjit::Error::kOk ||
        code.copy_flattened_data(span->data(), span->size()) != asmjit::Error::kOk) {
        throw sim::jit::JitError("armv7 jit: asmjit relocate/copy failed");
    }
    return runs_at;
}

#if !defined(__aarch64__) && !defined(__x86_64__)

bool host_supported() {
    return false;
}
Stubs emit_stubs(sim::jit::CodeMemory&, int32_t) {
    throw sim::jit::JitError("no armv7 JIT for this host");
}
void emit(asmjit::CodeHolder&, const Stubs&, Block&, const uint8_t*, Offsets*) {
}
void enter(const Stubs&, const Block&, uint32_t, Context&) {
}

#endif

JitCache::JitCache(int32_t context_offset, size_t code_bytes)
    : memory_(code_bytes), context_offset_(context_offset), stubs_(emit_stubs(memory_, context_offset)) {
    table_.assign(kChainTableSize, &g_nothing);
}

std::unique_ptr<Block> JitCache::translate(uint32_t key, uint32_t pa, std::vector<Insn> insns, const uint8_t* page) {
    auto block = std::make_unique<Block>();
    block->key = key;
    block->pa = pa;
    block->insns = std::move(insns);

    asmjit::CodeHolder code;
    code.init(asmjit::Environment::host());
    Offsets offsets;
    emit(code, stubs_, *block, page, &offsets);
    std::byte* const runs_at = install(memory_, code);
    if (!runs_at) {
        return nullptr;
    }
    std::memcpy(&block->entry, &runs_at, sizeof(runs_at));
    block->code = runs_at;
    for (Link& link : block->links) {
        link.jump = runs_at + link.jump_offset;
        link.stub = runs_at + link.stub_offset;
    }
    block->chain.key = key;
    block->chain.pa_page = pa >> 12;
    block->chain.count = block->count();
    block->chain.body = runs_at + offsets.body;
    block->chain.checked = runs_at + offsets.checked;
    block->chain.block = block.get();
    return block;
}

Block* JitCache::insert(uint32_t key, uint32_t pa, std::vector<Insn> insns, const uint8_t* page) {
    std::unique_ptr<Block> block = translate(key, pa, insns, page);
    if (!block) {
        clear();
        collect();
        memory_.reset();
        stubs_ = emit_stubs(memory_, context_offset_);
        stats.resets++;
        block = translate(key, pa, std::move(insns), page);
        if (!block) {
            return nullptr;
        }
    }
    stats.translated++;
    stats.native += block->native;
    stats.helpers += block->helpers;
    Block* raw = block.get();
    auto it = blocks_.find(key);
    if (it != blocks_.end()) {
        drop(std::move(it->second));
    }
    blocks_[key] = std::move(block);
    by_page_[pa >> 12].push_back(key);
    table_[(key >> 1) & (kChainTableSize - 1)] = &raw->chain;
    return raw;
}

void JitCache::patch(const Link& link, const std::byte* to) {
    // x86-64's displacement: from the end of its own four bytes
    memory_.patch_word(reinterpret_cast<uint32_t*>(link.jump), static_cast<uint32_t>(to - (link.jump + 4)));
}

void JitCache::link(Link& link, Block& to) {
    if (link.key != to.key || link.to != nullptr) {
        return;
    }
    patch(link, static_cast<const std::byte*>(link.same_page ? to.chain.body : to.chain.checked));
    link.to = &to;
    to.from.push_back(&link);
}

// Nothing enters the block any more: not the table, not a linked exit.
void JitCache::drop(std::unique_ptr<Block> block) {
    ChainEntry*& slot = table_[(block->key >> 1) & (kChainTableSize - 1)];
    if (slot == &block->chain) {
        slot = &g_nothing;
    }
    for (Link* link : block->from) {
        patch(*link, link->stub);
        link->to = nullptr;
    }
    block->from.clear();
    for (Link& link : block->links) {
        if (link.to) {
            std::erase(link.to->from, &link);
            link.to = nullptr;
        }
    }
    dropped_.push_back(std::move(block));
    stats.dropped++;
}

void JitCache::drop_page(uint32_t page) {
    auto it = by_page_.find(page);
    if (it == by_page_.end()) {
        return;
    }
    for (uint32_t key : it->second) {
        auto b = blocks_.find(key);
        if (b != blocks_.end() && (b->second->pa >> 12) == page) {
            drop(std::move(b->second));
            blocks_.erase(b);
        }
    }
    by_page_.erase(it);
}

// (every block goes, so no link between them needs undoing)
void JitCache::clear() {
    for (auto& [key, block] : blocks_) {
        dropped_.push_back(std::move(block));
        stats.dropped++;
    }
    blocks_.clear();
    by_page_.clear();
    std::fill(table_.begin(), table_.end(), &g_nothing);
}

}  // namespace sim::armv7::jit
