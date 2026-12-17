#include "core/version.h"

#include <cstdio>
#include <string_view>

namespace {

constexpr std::string_view kProgramName = "age-engine";

constexpr std::string_view kUsage = "Usage: age-engine --version | --help\n";

constexpr std::string_view kHelp =
    "age-engine - lift engine for AGE guest code\n"
    "\n"
    "Options:\n"
    "  --version  Print the project version and exit\n"
    "  --help     Print this help and exit\n";

void write_stdout(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
}

void write_stderr(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stderr);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string_view arg{argv[1]};
        if (arg == "--version") {
            write_stdout(kProgramName);
            std::fputc(' ', stdout);
            write_stdout(age::engine::version());
            std::fputc('\n', stdout);
            return 0;
        }
        if (arg == "--help") {
            write_stdout(kHelp);
            return 0;
        }
    }

    write_stderr(kUsage);
    return 2;
}
