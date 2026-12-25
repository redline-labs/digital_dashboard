#include "annotations/store.h"

#include <chrono>
#include <set>
#include <tuple>
#include <type_traits>

#include <sqlite3.h>

#include "core/core.h"

namespace sim::annotations {

namespace {

constexpr int kVersion = 1;

[[noreturn]] void fail(sqlite3* db, const std::string& what) {
    throw Error(what + ": " + sqlite3_errmsg(db));
}

void exec(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        fail(db, "annotations");
    }
}

class Statement {
   public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &s_, nullptr) != SQLITE_OK) {
            fail(db, "annotations");
        }
    }
    ~Statement() {
        sqlite3_finalize(s_);
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    template <class T>
    Statement& bind(const T& value) {
        bound_++;
        if constexpr (std::is_convertible_v<T, std::string_view>) {
            const std::string_view text = value;
            // SQLITE_TRANSIENT, whose own cast is an old-style one: SQLite copies the text
            const auto copy = reinterpret_cast<sqlite3_destructor_type>(intptr_t{-1});
            sqlite3_bind_text64(s_, bound_, text.data(), text.size(), copy, SQLITE_UTF8);
        } else if constexpr (std::is_integral_v<T>) {
            sqlite3_bind_int64(s_, bound_, value);
        } else {
            bound_--;
            return value ? bind(*value) : bind(nullptr);
        }
        return *this;
    }
    Statement& bind(std::nullptr_t) {
        sqlite3_bind_null(s_, ++bound_);
        return *this;
    }
    // True while there is a row.
    bool step() {
        const int rc = sqlite3_step(s_);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
            fail(db_, "annotations");
        }
        return rc == SQLITE_ROW;
    }
    // One that returns nothing, to be used again.
    void run() {
        step();
        sqlite3_reset(s_);
        bound_ = 0;
    }
    std::string text(int column) const {
        const auto* const t = reinterpret_cast<const char*>(sqlite3_column_text(s_, column));
        return t != nullptr ? std::string(t, size_t(sqlite3_column_bytes(s_, column))) : std::string();
    }
    std::optional<std::string> optional_text(int column) const {
        return is_null(column) ? std::nullopt : std::optional(text(column));
    }
    int64_t integer(int column) const {
        return sqlite3_column_int64(s_, column);
    }
    bool is_null(int column) const {
        return sqlite3_column_type(s_, column) == SQLITE_NULL;
    }

   private:
    sqlite3* db_;
    sqlite3_stmt* s_ = nullptr;
    int bound_ = 0;
};

Kind kind_of(const std::string& text) {
    const auto kind = parse_kind(text);
    if (!kind) {
        throw Error("annotations: the file has a \"" + text + "\", which this version does not know");
    }
    return *kind;
}
Status status_of(const std::string& text) {
    return parse_status(text).value_or(Status::Inferred);
}
std::string place(const Edit& e) {
    return std::string(kind_name(e.kind)) + " " + e.key + " " + e.field;
}

// Rolls back unless it was committed.
class Transaction {
   public:
    explicit Transaction(sqlite3* db) : db_(db) {
        exec(db, "BEGIN IMMEDIATE");
    }
    ~Transaction() {
        if (!done_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit() {
        exec(db_, "COMMIT");
        done_ = true;
    }

   private:
    sqlite3* db_;
    bool done_ = false;
};

}  // namespace

std::filesystem::path default_path(const Firmware& firmware) {
    return std::filesystem::path(core::paths::dataDir()) / "annotations" /
           (firmware.board + "-" + firmware.hash.substr(0, 16) + ".db");
}

struct Store::Impl {
    sqlite3* db = nullptr;
    std::filesystem::path path;
    Firmware firmware;
    ~Impl() {
        sqlite3_close(db);
    }
};

Store::Store(const std::filesystem::path& path, const Firmware& firmware) : impl_(std::make_unique<Impl>()) {
    impl_->path = path;
    impl_->firmware = firmware;
    if (path.has_parent_path()) {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            throw Error("cannot make " + path.parent_path().string() + ": " + error.message());
        }
    }
    if (sqlite3_open_v2(path.string().c_str(), &impl_->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        fail(impl_->db, path.string());
    }
    sqlite3* const db = impl_->db;
    sqlite3_busy_timeout(db, 5000);  // another process's edit
    try {
        Statement tables(db, "SELECT count(*), sum(name = 'meta') FROM sqlite_master");
        tables.step();
        const bool empty = tables.integer(0) == 0;
        if (!empty && tables.integer(1) == 0) {
            throw Error("not an annotations file");
        }
        const auto meta = [db](std::string_view name) {
            Statement s(db, "SELECT value FROM meta WHERE name = ?");
            return s.bind(name).step() ? s.text(0) : std::string();
        };
        if (!empty) {
            if (const std::string version = meta("version"); version != std::to_string(kVersion)) {
                throw Error("of version " + (version.empty() ? "?" : version) + "; this reads " + std::to_string(kVersion));
            }
            if (meta("firmware") != firmware.hash || meta("board") != firmware.board) {
                throw Error("about another firmware (" + meta("board") + " " + meta("firmware").substr(0, 16) + ")");
            }
            return;
        }
    } catch (const Error& e) {
        throw Error(path.string() + ": " + e.what());
    }
    Transaction transaction(db);
    exec(db, R"(
        CREATE TABLE IF NOT EXISTS meta(name TEXT PRIMARY KEY, value TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS change(
            id INTEGER PRIMARY KEY AUTOINCREMENT, at_ns INTEGER NOT NULL, author TEXT NOT NULL, reason TEXT NOT NULL,
            undoes INTEGER REFERENCES change(id));
        CREATE TABLE IF NOT EXISTS edit(
            change INTEGER NOT NULL REFERENCES change(id), kind TEXT NOT NULL, key TEXT NOT NULL, field TEXT NOT NULL,
            old_value TEXT, old_status TEXT, old_evidence TEXT, value TEXT, status TEXT NOT NULL, evidence TEXT NOT NULL,
            PRIMARY KEY(kind, key, field, change)) WITHOUT ROWID;
        CREATE INDEX IF NOT EXISTS edit_by_change ON edit(change);
        CREATE TABLE IF NOT EXISTS annotation(
            kind TEXT NOT NULL, key TEXT NOT NULL, field TEXT NOT NULL, value TEXT NOT NULL, status TEXT NOT NULL,
            evidence TEXT NOT NULL, change INTEGER NOT NULL REFERENCES change(id),
            PRIMARY KEY(kind, key, field)) WITHOUT ROWID;)");
    Statement put(db, "INSERT OR IGNORE INTO meta VALUES(?, ?)");
    put.bind("version").bind(std::to_string(kVersion));
    put.run();
    put.bind("board").bind(firmware.board);
    put.run();
    put.bind("firmware").bind(firmware.hash);
    put.run();
    transaction.commit();
}
Store::~Store() = default;

const std::filesystem::path& Store::path() const {
    return impl_->path;
}
const Firmware& Store::firmware() const {
    return impl_->firmware;
}

int64_t Store::version() const {
    Statement s(impl_->db, "SELECT coalesce(max(id), 0) FROM change");
    s.step();
    return s.integer(0);
}

std::vector<Annotation> Store::all() const {
    Statement s(impl_->db, "SELECT kind, key, field, value, status, evidence, change FROM annotation ORDER BY kind, key, field");
    std::vector<Annotation> out;
    while (s.step()) {
        out.push_back({kind_of(s.text(0)), s.text(1), s.text(2), s.text(3), status_of(s.text(4)), s.text(5), s.integer(6)});
    }
    return out;
}

int64_t Store::apply(std::span<const Edit> edits, const std::string& author, const std::string& reason,
                     const Check& check) {
    return write(edits, author, reason, std::nullopt, check);
}

int64_t Store::undo(int64_t change, const std::string& author, const Check& check) {
    std::vector<Edit> back;
    {
        // Refused where something else is there now than the change left. By what is there and not by who was last:
        // when that was an undo too, one can go on back.
        Statement s(impl_->db, R"(
            SELECT kind, key, field, old_value, old_status, old_evidence,
                   (SELECT max(change) FROM edit AS later
                    WHERE later.kind = edit.kind AND later.key = edit.key AND later.field = edit.field),
                   now.value IS edit.value AND
                   (edit.value IS NULL OR (now.status = edit.status AND now.evidence = edit.evidence))
            FROM edit LEFT JOIN annotation AS now USING (kind, key, field)
            WHERE edit.change = ? ORDER BY kind, key, field)");
        s.bind(change);
        while (s.step()) {
            Edit e{kind_of(s.text(0)), s.text(1), s.text(2), s.optional_text(3), status_of(s.text(4)), s.text(5), true};
            if (s.integer(7) == 0) {
                throw Error("change " + std::to_string(change) + " cannot be undone: change " + std::to_string(s.integer(6)) +
                            " changed " + place(e) + " again");
            }
            back.push_back(std::move(e));
        }
    }
    if (back.empty()) {
        throw Error("there is no change " + std::to_string(change));
    }
    return write(back, author, "undo of " + std::to_string(change), change, check);
}

int64_t Store::write(std::span<const Edit> edits, const std::string& author, const std::string& reason,
                     std::optional<int64_t> undoes, const Check& check) {
    if (author.empty()) {
        throw Error("a change needs an author");
    }
    std::set<std::tuple<Kind, std::string, std::string>> seen;
    for (const Edit& e : edits) {
        const Field* const field = find_field(e.kind, e.field);
        if (field == nullptr) {
            throw Error("a " + std::string(kind_name(e.kind)) + " has no \"" + e.field + "\"");
        }
        if (e.key.empty()) {
            throw Error("a " + std::string(kind_name(e.kind)) + " without a key");
        }
        if (!seen.emplace(e.kind, e.key, e.field).second) {
            throw Error(place(e) + ": twice in one change");
        }
        if (e.value) {
            if (const std::string_view problem = value_problem(*field, *e.value); !problem.empty()) {
                throw Error(place(e) + ": " + std::string(problem));
            }
            if (e.status == Status::Confirmed && e.evidence.empty() && !undoes) {
                throw Error(place(e) + ": confirmed by what? It needs evidence");
            }
        }
    }

    sqlite3* const db = impl_->db;
    Transaction transaction(db);
    int64_t id = 0;
    for (const Edit& e : edits) {
        const std::string_view kind = kind_name(e.kind);
        std::optional<std::string> value, status, evidence;
        {
            Statement now(db, "SELECT value, status, evidence FROM annotation WHERE kind = ? AND key = ? AND field = ?");
            if (now.bind(kind).bind(e.key).bind(e.field).step()) {
                value = now.text(0);
                status = now.text(1);
                evidence = now.text(2);
            }
        }
        const bool same = value == e.value && (!value || status_of(*status) == e.status);
        // an edit need not repeat the evidence; an undo says what it was
        if (same && (!value || (e.evidence.empty() && !undoes) || e.evidence == *evidence)) {
            continue;
        }
        const bool confirmed = value && status_of(*status) == Status::Confirmed && !e.replace_confirmed;
        // Repeating a confirmed name beside something new is not taking the confirmation back.
        if (confirmed && value == e.value && e.status == Status::Inferred) {
            continue;
        }
        if (confirmed && !same) {
            throw Error(place(e) + " is confirmed as \"" + *value + "\"" + (evidence->empty() ? "" : " (" + *evidence + ")") +
                        ": to change it all the same, set replace_confirmed");
        }
        if (id == 0) {
            Statement begin(db, "INSERT INTO change(at_ns, author, reason, undoes) VALUES(?, ?, ?, ?)");
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            begin.bind(int64_t{std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()})
                .bind(author).bind(reason).bind(undoes);
            begin.run();
            id = sqlite3_last_insert_rowid(db);
        }
        Statement log(db, "INSERT INTO edit(change, kind, key, field, old_value, old_status, old_evidence, value, status, "
                          "evidence) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        log.bind(id).bind(kind).bind(e.key).bind(e.field).bind(value).bind(status)
            .bind(evidence).bind(e.value).bind(status_name(e.status)).bind(e.evidence);
        log.run();
        if (e.value) {
            Statement put(db, "INSERT OR REPLACE INTO annotation(kind, key, field, value, status, evidence, change) "
                              "VALUES(?, ?, ?, ?, ?, ?, ?)");
            put.bind(kind).bind(e.key).bind(e.field).bind(*e.value)
                .bind(status_name(e.status)).bind(e.evidence).bind(id);
            put.run();
        } else {
            Statement drop(db, "DELETE FROM annotation WHERE kind = ? AND key = ? AND field = ?");
            drop.bind(kind).bind(e.key).bind(e.field);
            drop.run();
        }
    }
    if (id == 0) {
        return 0;
    }
    {
        // after all of the edits, so that two things can swap names
        Statement twice(db, "SELECT value, min(key), max(key) FROM annotation WHERE field = 'name' AND kind IN ('function', "
                            "'data') GROUP BY value HAVING count(*) > 1");
        if (twice.step()) {
            throw Error("\"" + twice.text(0) + "\" would be the name of both " + twice.text(1) + " and " + twice.text(2));
        }
    }
    if (check) {
        if (const std::string problem = check(all()); !problem.empty()) {
            throw Error(problem);
        }
    }
    transaction.commit();
    return id;
}

std::vector<Change> Store::history(size_t limit, std::optional<Kind> kind, const std::string& key) const {
    Statement changes(impl_->db, R"(
        SELECT id, at_ns, author, reason, undoes FROM change
        WHERE ?1 IS NULL OR EXISTS(SELECT 1 FROM edit WHERE change = change.id AND kind = ?1 AND key = ?2)
        ORDER BY id DESC LIMIT ?3)");
    changes.bind(kind ? std::optional(std::string(kind_name(*kind))) : std::nullopt).bind(key).bind(int64_t(limit));
    std::vector<Change> out;
    while (changes.step()) {
        Change c{changes.integer(0), changes.integer(1), changes.text(2), changes.text(3), std::nullopt, {}};
        if (!changes.is_null(4)) {
            c.undoes = changes.integer(4);
        }
        Statement steps(impl_->db, "SELECT kind, key, field, old_value, value, status, evidence FROM edit WHERE change = ? "
                                   "ORDER BY kind, key, field");
        steps.bind(c.id);
        while (steps.step()) {
            c.steps.push_back({kind_of(steps.text(0)), steps.text(1), steps.text(2), steps.optional_text(3),
                               steps.optional_text(4), status_of(steps.text(5)), steps.text(6)});
        }
        out.push_back(std::move(c));
    }
    return out;
}

}  // namespace sim::annotations
