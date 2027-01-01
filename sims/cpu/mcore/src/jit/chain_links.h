// The chain links of one translator's blocks: handed out one after the other, and forgotten together with the code.
#pragma once

#include <cstddef>

#include "jit/native_abi.h"

namespace sim::mcore::jit {

class ChainLinkPool {
   public:
    // Room for `capacity`, of which only what is used takes memory. Throws JitError if the host refuses.
    explicit ChainLinkPool(size_t capacity);
    ~ChainLinkPool();
    ChainLinkPool(const ChainLinkPool&) = delete;
    ChainLinkPool& operator=(const ChainLinkPool&) = delete;

    ChainLink* allocate();  // not filled; null: there is no room
    void reset() {
        used_ = 0;
    }

   private:
    ChainLink* links_ = nullptr;
    size_t capacity_ = 0;
    size_t used_ = 0;
};

}  // namespace sim::mcore::jit
