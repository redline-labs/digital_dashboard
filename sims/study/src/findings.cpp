#include "findings.h"

#include <unistd.h>

#include <concepts>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/files.h"
#include "common/sha256.h"

namespace sim::study {

namespace {

constexpr std::string_view kMagic = "simulator study 1\n";
constexpr size_t kHash = 64;

// What a file has of each struct, for writing and reading alike. A member that is added to one stops the build here.
template <class F>
void members(auto& f, F&& use) {
    using T = std::remove_cvref_t<decltype(f)>;
    if constexpr (std::same_as<T, decompile::Reference>) {
        auto& [kind, from, to] = f;
        use(kind, from, to);
    } else if constexpr (std::same_as<T, decompile::Range>) {
        auto& [first, last] = f;
        use(first, last);
    } else if constexpr (std::same_as<T, decompile::Callee>) {
        auto& [address, parameters, kept, returns, called_from] = f;
        use(address, parameters, kept, returns, called_from);
    } else if constexpr (std::same_as<T, decompile::Flow::Step>) {
        auto& [call, next, other] = f;
        use(call, next, other);
    } else if constexpr (std::same_as<T, decompile::Flow>) {
        auto& [start, steps] = f;
        use(start, steps);
    } else if constexpr (std::same_as<T, annotations::Annotation>) {
        auto& [kind, key, field, value, status, evidence, change] = f;
        use(kind, key, field, value, status, evidence, change);
    } else if constexpr (std::same_as<T, Analysis>) {
        auto& [state, calls, tails, leads_to, calls_at, jumps, flow, references, constants, code, warnings,
               not_found, parameters, kept, error, given, never, whole, told] = f;
        use(state, calls, tails, leads_to, calls_at, jumps, flow, references, constants, code, warnings,
            not_found, parameters, kept, error, given, never, whole, told);
    } else {
        static_assert(std::same_as<T, Findings>);
        auto& [annotations, functions, called, analyses] = f;
        use(annotations, functions, called, analyses);
    }
}

template <class T>
concept Plain = std::is_arithmetic_v<T> || std::is_enum_v<T>;

class Writer {
   public:
    template <class T>
    void put(const T& value) {
        if constexpr (Plain<T>) {
            bytes_.append(reinterpret_cast<const char*>(&value), sizeof(value));
        } else if constexpr (requires { value.has_value(); }) {
            put(value.has_value());
            if (value) {
                put(*value);
            }
        } else if constexpr (requires { typename T::first_type; }) {
            put(value.first);
            put(value.second);
        } else if constexpr (requires { value.size(); }) {
            put(uint32_t(value.size()));
            for (const auto& each : value) {
                put(each);
            }
        } else {
            members(value, [this](const auto&... each) { (this->put(each), ...); });
        }
    }
    const std::string& bytes() const { return bytes_; }

   private:
    std::string bytes_;
};

class Reader {
   public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}

    template <class T>
    void get(T& value) {
        if constexpr (Plain<T>) {
            if (bytes_.size() < sizeof(value)) {
                throw std::runtime_error("it ends early");
            }
            std::memcpy(&value, bytes_.data(), sizeof(value));
            bytes_.remove_prefix(sizeof(value));
        } else if constexpr (requires { value.has_value(); }) {
            if (read<bool>()) {
                get(value.emplace());
            }
        } else if constexpr (requires { value.size(); }) {
            for (auto count = read<uint32_t>(); count != 0; count--) {
                if constexpr (requires { typename T::mapped_type; }) {
                    auto key = read<typename T::key_type>();
                    get(value[std::move(key)]);
                } else {
                    value.insert(value.end(), read<typename T::value_type>());
                }
            }
        } else {
            members(value, [this](auto&... each) { (this->get(each), ...); });
        }
    }
    bool done() const { return bytes_.empty(); }

   private:
    template <class T>
    T read() {
        T value{};
        get(value);
        return value;
    }
    std::string_view bytes_;
};

std::string hash_of(std::string_view made_by, std::string_view bytes) {
    common::Sha256 hash;
    hash.add(made_by);
    hash.add(bytes);
    return hash.hex();
}

}  // namespace

// The hash is of `made_by` as well: that is all that is said of it.
void write_findings(const std::filesystem::path& file, const std::string& made_by, const Findings& findings) {
    Writer writer;
    writer.put(findings);
    std::filesystem::path partial = file;
    partial += ".partial" + std::to_string(::getpid());
    std::ofstream out(partial, std::ios::binary);
    out << kMagic << hash_of(made_by, writer.bytes()) << writer.bytes();
    out.close();
    std::error_code error;
    if (out) {
        std::filesystem::rename(partial, file, error);
    }
    if (!out || error) {  // the next time takes as long, and that is all
        SPDLOG_WARN("cannot write {}", file.string());
        std::filesystem::remove(partial, error);
    }
}

std::optional<Findings> read_findings(const std::filesystem::path& file, const std::string& made_by) {
    std::error_code error;
    if (!std::filesystem::exists(file, error)) {
        return std::nullopt;
    }
    try {
        const std::string text = common::read_text_file(file);
        std::string_view bytes = text;
        if (!bytes.starts_with(kMagic) || bytes.size() < kMagic.size() + kHash) {
            throw std::runtime_error("it is something else");
        }
        const std::string_view hash = bytes.substr(kMagic.size(), kHash);
        bytes.remove_prefix(kMagic.size() + kHash);
        if (hash != hash_of(made_by, bytes)) {
            throw std::runtime_error("it is damaged, or of another build");
        }
        std::optional<Findings> out(std::in_place);
        Reader reader(bytes);
        reader.get(*out);
        if (!reader.done()) {
            throw std::runtime_error("it goes on after its end");
        }
        return out;
    } catch (const std::runtime_error& e) {
        SPDLOG_INFO("what was found before is not used: {}: {}", file.string(), e.what());
        return std::nullopt;
    }
}

}  // namespace sim::study
