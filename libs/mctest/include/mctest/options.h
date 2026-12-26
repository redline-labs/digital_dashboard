// What a test program is told on its command line, as --name=value or --name value:
//
//   const mctest::Option kDump{"dump", "the directory of a unit's flash dump"};
//   if (kDump.value().empty()) { mctest::skip("no --dump"); return; }
//
// Every Option is declared at namespace scope and is known by name before main() runs, so a misspelt one is an error
// rather than a test that skips for want of its input. The runner (test.h) parses them; a program with its own main()
// calls parse_options itself. What needs a file kept outside the tree takes its path this way, and an empty value
// (what CMake passes for a path nobody configured) is the same as none.
#pragma once

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mctest {

class Option;

inline std::vector<Option*>& options() {
    static std::vector<Option*> all;
    return all;
}

class Option {
   public:
    Option(const char* name, const char* help) : name_(name), help_(help) {
        options().push_back(this);
    }
    Option(const Option&) = delete;
    Option& operator=(const Option&) = delete;

    const std::string& value() const {
        return value_;
    }
    const std::string& name() const {
        return name_;
    }
    const std::string& help() const {
        return help_;
    }
    void set(std::string_view value) {
        value_ = value;
    }

   private:
    std::string name_;
    std::string help_;
    std::string value_;
};

// Sets the options from the arguments and returns the others in order. nullopt, having said why on stderr, for an
// option this program does not have or one without a value: the caller exits 2.
inline std::optional<std::vector<std::string>> parse_options(int argc, const char* const* argv) {
    std::vector<std::string> others;
    for (int k = 1; k < argc; k++) {
        const std::string_view arg = argv[k];
        if (!arg.starts_with("--")) {
            others.emplace_back(arg);
            continue;
        }
        const size_t equals = arg.find('=');
        const std::string_view name = arg.substr(2, equals == std::string_view::npos ? equals : equals - 2);
        Option* option = nullptr;
        for (Option* const candidate : options()) {
            if (candidate->name() == name) {
                option = candidate;
            }
        }
        if (option == nullptr) {
            std::fprintf(stderr, "no option --%.*s; this program has:\n", int(name.size()), name.data());
            for (const Option* const known : options()) {
                std::fprintf(stderr, "  --%s  %s\n", known->name().c_str(), known->help().c_str());
            }
            return std::nullopt;
        }
        if (equals != std::string_view::npos) {
            option->set(arg.substr(equals + 1));
        } else if (k + 1 < argc && !std::string_view(argv[k + 1]).starts_with("--")) {
            option->set(argv[++k]);
        } else {
            std::fprintf(stderr, "--%s needs a value: %s\n", option->name().c_str(), option->help().c_str());
            return std::nullopt;
        }
    }
    return others;
}

}  // namespace mctest
