// What people and agents have worked out about a firmware, in an SQLite file: names, types, prototypes, comments. One
// file per firmware, kept outside the tree, because it is derived from the vendor's code.
//
// Every edit is of one field of one thing and belongs to a change, which has an author and is applied whole or not at
// all. Nothing is lost: a change can be undone by another. A confirmed value is only replaced by an edit that says that
// it means to.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "annotations/schema.h"

namespace sim::annotations {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Annotation {
    Kind kind{};
    std::string key;
    std::string field;
    std::string value;
    Status status = Status::Inferred;
    std::string evidence;
    int64_t change = 0;  // that made it so
    bool operator==(const Annotation&) const = default;
};

struct Edit {
    Kind kind{};
    std::string key;
    std::string field;
    std::optional<std::string> value;  // none: remove it
    Status status = Status::Inferred;
    std::string evidence;  // what it is known from; a confirmed value needs some
    bool replace_confirmed = false;
};

struct Change {
    int64_t id = 0;
    int64_t at_ns = 0;  // since 1970
    std::string author;
    std::string reason;
    std::optional<int64_t> undoes;
    struct Step {
        Kind kind{};
        std::string key;
        std::string field;
        std::optional<std::string> before;
        std::optional<std::string> after;
        Status status = Status::Inferred;  // of what is there after
        std::string evidence;
    };
    std::vector<Step> steps;
};

// Which firmware a file is about.
struct Firmware {
    std::string board;
    std::string hash;  // SHA-256 of its code, hex
};

// annotations/BOARD-HASH.db in core::paths::dataDir() ($REDLINE_DATA_DIR, or the user's data directory)
std::filesystem::path default_path(const Firmware& firmware);

class Store {
   public:
    // Opens the file, or makes it. Throws Error: not one of ours, of another firmware, of a later version.
    Store(const std::filesystem::path& path, const Firmware& firmware);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // Everything there is, ordered by kind, key and field.
    std::vector<Annotation> all() const;

    // Looks at everything there would be, and says what is wrong with it, or "".
    using Check = std::function<std::string(const std::vector<Annotation>&)>;

    // All of the edits as one change, or none and an Error that says why. Its number; 0 if they changed nothing.
    int64_t apply(std::span<const Edit> edits, const std::string& author, const std::string& reason,
                  const Check& check = {});
    // Puts back what a change replaced, as a change of its own. Not if something was changed again since.
    int64_t undo(int64_t change, const std::string& author, const Check& check = {});

    // The newest first; of one thing if `key` is given.
    std::vector<Change> history(size_t limit, std::optional<Kind> kind = {}, const std::string& key = {}) const;
    // The newest change's number: another process may have made it.
    int64_t version() const;

    const std::filesystem::path& path() const;
    const Firmware& firmware() const;

   private:
    int64_t write(std::span<const Edit> edits, const std::string& author, const std::string& reason,
                  std::optional<int64_t> undoes, const Check& check);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// As text, a line of JSON for each thing, in order, so that versions can be compared and merged. Without the history.
std::string to_text(const Firmware& firmware, std::span<const Annotation> annotations);
// The edits that make a text's annotations. Throws Error naming the line; also for another firmware's.
std::vector<Edit> from_text(const std::string& text, const Firmware& firmware);

}  // namespace sim::annotations
