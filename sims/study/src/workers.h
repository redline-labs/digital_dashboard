// The same question about each of many functions, on as many threads as it is worth. Each thread has a decompiler of
// its own, told the same as the others; an answer that depends on nothing else is the same on any of them.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

#include "decompile/decompiler.h"

namespace sim::study {

struct Worker {
    std::unique_ptr<decompile::Program> program;
    std::unique_ptr<decompile::Decompiler> decompiler;
};

class Workers {
   public:
    // `most`: how many threads; 0 for as many as the machine has. `declare` is called on each of them.
    using Declare = std::function<std::unique_ptr<decompile::Decompiler>(decompile::Program&)>;
    Workers(const decompile::Program& program, Declare declare, unsigned most = 0);

    using Ask = std::function<void(Worker&, size_t k)>;
    // `ask` for each k below `count`, in any order. What it throws ends all, and is thrown here.
    void each(size_t count, const Ask& ask) { in_order(std::vector<std::vector<size_t>>(count), ask); }
    // Each once those that `after` has for it are done; all of these are lower than it is.
    void in_order(const std::vector<std::vector<size_t>>& after, const Ask& ask);

   private:
    const decompile::Program& program_;
    const Declare declare_;
    std::vector<Worker> workers_;
};

}  // namespace sim::study
