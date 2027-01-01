#include <array>
#include <cstdio>

#include <spdlog/spdlog.h>

#include "cli/output.h"
#include "pdm_config/image.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"
#include "pdmtool/cal_header.h"
#include "pdmtool/files.h"
#include "pdmtool/program.h"
#include "verb_helpers.h"

namespace pdmtool {

namespace {

void files_option(cxxopts::Options& options) {
    options.add_options()("files", "The .pdm files", cxxopts::value<std::vector<std::string>>());
    options.parse_positional({"files"});
    options.positional_help("FILE.pdm...");
}

std::vector<std::string> files_of(const ::cli::Context& context) {
    return context.has("files") ? context.args()["files"].as<std::vector<std::string>>() : std::vector<std::string>{};
}

int check(::cli::Context& context) {
    const auto files = files_of(context);
    if (files.empty()) {
        context.printUsage();
        return ::cli::kUsage;
    }
    int result = ::cli::kOk;
    for (const std::string& file : files) {
        try {
            const Loaded loaded = load_configuration(file);
            ::cli::out("{}: {}", file, loaded.summary);
            if (!acceptable(loaded, file)) {
                result = ::cli::kFailure;
            }
        } catch (const std::exception& e) {
            SPDLOG_ERROR("{}: {}", file, e.what());
            result = ::cli::kFailure;
        }
    }
    return result;
}

void format_options(cxxopts::Options& options) {
    files_option(options);
    options.add_options()("check", "Only say which files would change; exit 1 if any");
}

int format(::cli::Context& context) {
    const auto files = files_of(context);
    if (files.empty()) {
        context.printUsage();
        return ::cli::kUsage;
    }
    int result = ::cli::kOk;
    for (const std::string& file : files) {
        try {
            const std::string before = read_text(file);
            const std::string after = pdm_config::write_pdm(pdm_config::parse_pdm(before));
            if (before == after) {
                continue;
            }
            if (context.flag("check")) {
                ::cli::out("{} needs formatting", file);
                result = ::cli::kFailure;
            } else {
                write_text(file, after);
                ::cli::out("formatted {}", file);
            }
        } catch (const std::exception& e) {
            SPDLOG_ERROR("{}: {}", file, e.what());
            result = ::cli::kFailure;
        }
    }
    return result;
}

void compile_options(cxxopts::Options& options) {
    options.add_options()("file", "The .pdm file", cxxopts::value<std::string>())(
        "out", "The image to write (default: beside the file, as .bin)", cxxopts::value<std::string>());
    options.parse_positional({"file"});
    options.positional_help("FILE.pdm");
}

int compile(::cli::Context& context) {
    const auto file = context.requireString("file");
    if (!file) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        const Loaded loaded = load_configuration(*file);
        if (!acceptable(loaded, *file)) {
            return ::cli::kFailure;
        }
        const std::string out =
            context.stringOr("out", std::filesystem::path(*file).replace_extension(".bin").string());
        write_bytes(out, loaded.data);
        ::cli::out("{}: {}", out, loaded.summary);
        return ::cli::kOk;
    });
}

void unpack_options(cxxopts::Options& options) {
    options.add_options()("file", "An image: from compile, pull or dump", cxxopts::value<std::string>())(
        "out", "The .pdm file to write (default: standard output)", cxxopts::value<std::string>());
    options.parse_positional({"file"});
    options.positional_help("IMAGE.bin");
}

int unpack(::cli::Context& context) {
    const auto file = context.requireString("file");
    if (!file) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        const std::string text = stored_file(read_bytes(*file));
        if (context.has("out")) {
            write_text(context.stringOr("out", ""), text);
        } else {
            std::fwrite(text.data(), 1, text.size(), stdout);
        }
        return ::cli::kOk;
    });
}

void cal_header_options(cxxopts::Options& options) {
    options.add_options()("block", "current_cal.bin from a dump", cxxopts::value<std::string>())(
        "name", "The constant's suffix (kCurrentCal<Name>)", cxxopts::value<std::string>()->default_value("dumped"));
    options.parse_positional({"block"});
    options.positional_help("current_cal.bin");
}

int cal_header(::cli::Context& context) {
    const auto path = context.requireString("block");
    if (!path) {
        return ::cli::kUsage;
    }
    return guarded([&] {
        const std::string source = std::filesystem::path(*path).filename().string();
        std::string header = current_cal_header(read_bytes(*path), source, context.stringOr("name", "dumped"));
        header.pop_back();  // cli::out ends the line itself
        ::cli::out("{}", header);
        return ::cli::kOk;
    });
}

constexpr std::array<::cli::Verb, 5> kVerbs{{
    {"check", "Report errors in .pdm files, and how much of a PDM they use", files_option, check},
    {"format", "Rewrite .pdm files as PDM Manager saves them, so that git shows real changes", format_options, format},
    {"compile", "Compile a .pdm file into a flash image", compile_options, compile},
    {"unpack", "Extract the .pdm file stored in a flash image", unpack_options, unpack},
    {"cal-header", "Turn a dumped current calibration into sims/boards/pdm32's C++ header", cal_header_options,
     cal_header},
}};

}  // namespace

std::span<const ::cli::Verb> file_verbs() {
    return kVerbs;
}

bool acceptable(const Loaded& loaded, const std::string& file) {
    for (const std::string& problem : loaded.problems) {
        SPDLOG_ERROR("{}: {}", file, problem);
    }
    if (!loaded.complete) {
        SPDLOG_WARN("{}: the .pdm file itself does not fit in the PDM. The PDM will work, but neither pull nor PDM "
                    "Manager's Get Configuration can read it back", file);
    }
    return loaded.problems.empty();
}

std::string stored_file(std::span<const uint8_t> data) {
    const auto split = pdm_config::split_image(data);
    std::string text = pdm_config::stored_length(split.stored) == 0 ? "" : pdm_config::stored_pdm_file(split.stored);
    if (text.empty()) {
        throw pdm_config::ConfigError("there is no .pdm file stored behind the image");
    }
    return text;
}

}  // namespace pdmtool
