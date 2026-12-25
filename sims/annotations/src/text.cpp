#include <sstream>

#include <nlohmann/json.hpp>

#include "annotations/store.h"

namespace sim::annotations {

namespace {
using json = nlohmann::ordered_json;
constexpr int kFormat = 1;
}  // namespace

std::string to_text(const Firmware& firmware, std::span<const Annotation> annotations) {
    std::string out = json{{"annotations", kFormat}, {"board", firmware.board}, {"firmware", firmware.hash}}.dump() + "\n";
    for (size_t k = 0; k < annotations.size();) {
        const Annotation& first = annotations[k];
        json line{{"kind", kind_name(first.kind)}, {"key", first.key}};
        for (; k < annotations.size() && annotations[k].kind == first.kind && annotations[k].key == first.key; k++) {
            const Annotation& a = annotations[k];
            json& field = line[a.field] = {{"value", a.value}, {"status", status_name(a.status)}};
            if (!a.evidence.empty()) {
                field["evidence"] = a.evidence;
            }
        }
        out += line.dump() + "\n";
    }
    return out;
}

std::vector<Edit> from_text(const std::string& text, const Firmware& firmware) {
    std::vector<Edit> out;
    std::istringstream in(text);
    size_t number = 0;
    for (std::string line; std::getline(in, line);) {
        number++;
        const auto bad = [&](const std::string& why) { return Error("line " + std::to_string(number) + ": " + why); };
        try {
            const json j = json::parse(line);
            if (number == 1) {
                if (j.value("annotations", 0) != kFormat) {
                    throw bad("not annotations, or of another version");
                }
                if (j.at("firmware") != firmware.hash || j.at("board") != firmware.board) {
                    throw bad("about another firmware");
                }
                continue;
            }
            const auto kind = parse_kind(j.at("kind").get<std::string>());
            if (!kind) {
                throw bad("no such kind");
            }
            const auto key = j.at("key").get<std::string>();
            for (const auto& [name, field] : j.items()) {
                if (name == "kind" || name == "key") {
                    continue;
                }
                const auto status = parse_status(field.value("status", "inferred"));
                if (!status) {
                    throw bad(name + ": inferred or confirmed");
                }
                out.push_back({*kind, key, name, field.at("value").get<std::string>(), *status,
                               field.value("evidence", ""), false});
            }
        } catch (const json::exception& e) {
            throw bad(e.what());
        }
    }
    if (number == 0) {
        throw Error("there is nothing in it");
    }
    return out;
}

}  // namespace sim::annotations
