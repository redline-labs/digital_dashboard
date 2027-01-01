#include "jit/chain_links.h"

#include <sys/mman.h>

#include <cerrno>
#include <cstring>
#include <new>
#include <string>

#include "common/jit/jit_error.h"

namespace sim::mcore::jit {

ChainLinkPool::ChainLinkPool(size_t capacity) : capacity_(capacity) {
    void* const mapped =
        mmap(nullptr, capacity * sizeof(ChainLink), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mapped == MAP_FAILED) {
        throw sim::jit::JitError(std::string("chain links: mmap: ") + std::strerror(errno));
    }
    links_ = static_cast<ChainLink*>(mapped);
}

ChainLinkPool::~ChainLinkPool() {
    munmap(links_, capacity_ * sizeof(ChainLink));
}

ChainLink* ChainLinkPool::allocate() {
    return used_ == capacity_ ? nullptr : new (&links_[used_++]) ChainLink();
}

}  // namespace sim::mcore::jit
