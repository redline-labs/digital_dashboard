#include "common/profile.h"

#include <array>
#include <charconv>
#include <format>
#include <iterator>
#include <optional>
#include <stdexcept>

namespace sim::common {

namespace {

constexpr std::string_view kMagic = "sim-profile";
constexpr std::string_view kVersion = "1";

std::string_view way_name(Profile::Way way) {
    switch (way) {
        case Profile::Way::Call: return "call";
        case Profile::Way::Jump: return "jump";
        case Profile::Way::Return: return "return";
    }
    return "?";
}
std::optional<Profile::Way> parse_way(std::string_view text) {
    for (const Profile::Way way : {Profile::Way::Call, Profile::Way::Jump, Profile::Way::Return}) {
        if (text == way_name(way)) {
            return way;
        }
    }
    return std::nullopt;
}

// The words of a line. More than any line has are not kept, only counted.
struct Words {
    std::array<std::string_view, 6> word;
    size_t count = 0;
    explicit Words(std::string_view line) {
        while (!line.empty()) {
            const size_t end = line.find(' ');
            if (count < word.size()) {
                word[count] = line.substr(0, end);
            }
            count++;
            line = end == std::string_view::npos ? std::string_view() : line.substr(end + 1);
        }
    }
};

template <class T>
T number(std::string_view text, int base) {
    T value{};
    const char* const last = text.data() + text.size();
    const auto [end, error] = std::from_chars(text.data(), last, value, base);
    if (error != std::errc{} || end != last || text.empty()) {
        throw std::runtime_error("\"" + std::string(text) + "\" is not a number that fits");
    }
    return value;
}
uint32_t address(std::string_view text) {
    return number<uint32_t>(text, 16);
}
uint64_t amount(std::string_view text) {
    return number<uint64_t>(text, 10);
}

void read_line(const Words& w, Profile& out) {
    const std::string_view kind = w.word[0];
    if (kind == "I" && w.count == 3) {
        out.instructions.push_back({address(w.word[1]), amount(w.word[2]), false, 0});
    } else if (kind == "C" && w.count == 4) {
        out.instructions.push_back({address(w.word[1]), amount(w.word[2]), true, amount(w.word[3])});
    } else if (kind == "B" && w.count == 5) {
        const auto way = parse_way(w.word[1]);
        if (!way) {
            throw std::runtime_error("neither a call, a jump nor a return");
        }
        out.branches.push_back({*way, address(w.word[2]), address(w.word[3]), amount(w.word[4])});
    } else if ((kind == "R" || kind == "W") && w.count == 5) {
        out.accesses.push_back(
            {address(w.word[1]), address(w.word[2]), number<uint8_t>(w.word[3], 10), kind == "W", amount(w.word[4])});
    } else if (kind == "M" && w.count == 5) {
        out.moves.push_back({address(w.word[1]), address(w.word[2]), number<uint8_t>(w.word[3], 10), amount(w.word[4])});
    } else {
        throw std::runtime_error("not a line of a profile");
    }
}

}  // namespace

std::string to_text(const Profile& p) {
    std::string out = std::format("{} {} {} {}\n", kMagic, kVersion, p.board, p.firmware);
    const auto end = std::back_inserter(out);
    for (const Profile::Instruction& i : p.instructions) {
        if (i.conditional) {
            std::format_to(end, "C {:06X} {} {}\n", i.at, i.count, i.taken);
        } else {
            std::format_to(end, "I {:06X} {}\n", i.at, i.count);
        }
    }
    for (const Profile::Branch& b : p.branches) {
        std::format_to(end, "B {} {:06X} {:06X} {}\n", way_name(b.way), b.from, b.to, b.count);
    }
    for (const Profile::Access& a : p.accesses) {
        std::format_to(end, "{} {:06X} {:06X} {} {}\n", a.write ? 'W' : 'R', a.from, a.to, a.size, a.count);
    }
    for (const Profile::Move& m : p.moves) {
        std::format_to(end, "M {:06X} {:06X} {} {}\n", m.from, m.to, m.size, m.count);
    }
    return out;
}

Profile profile_from_text(std::string_view text) {
    Profile out;
    size_t line = 0;
    while (!text.empty()) {
        line++;
        const size_t end = text.find('\n');
        if (end == std::string_view::npos) {
            throw std::runtime_error("the profile ends in the middle of line " + std::to_string(line));
        }
        const Words words(text.substr(0, end));
        text.remove_prefix(end + 1);
        if (line == 1) {
            if (words.count != 4 || words.word[0] != kMagic || words.word[1] != kVersion) {
                throw std::runtime_error("it is not a profile, or not one of this version");
            }
            out.board = words.word[2];
            out.firmware = words.word[3];
            continue;
        }
        try {
            read_line(words, out);
        } catch (const std::runtime_error& e) {
            throw std::runtime_error("line " + std::to_string(line) + ": " + e.what());
        }
    }
    if (line == 0) {
        throw std::runtime_error("the profile is empty");
    }
    return out;
}

}  // namespace sim::common
