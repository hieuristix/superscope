#include <csignal>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include "launcher.h"
#include "launcher/commands.h"
#include "launcher/repl.h"

namespace {

ss::Launcher* g_launcher = nullptr;

void handle_signal(int) {
    if (g_launcher) g_launcher->cleanup();
    std::_Exit(0);
}

}  // namespace

int main(int argc, char* argv[]) {
    using namespace ss;

    uint32_t offset = 0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--offset") {
            if (i + 1 >= argc || !parse_u32(argv[++i], offset) ||
                offset == std::numeric_limits<uint32_t>::max()) {
                std::cerr << "Invalid --offset value.\n";
                return 1;
            }
        } else {
            std::cerr << "Unknown argument: " << arg << "\nUsage: launcher [--offset <uint32>]\n";
            return 1;
        }
    }

#ifdef SS_ROOT_DIR
    std::string root = SS_ROOT_DIR;
#else
    std::string root = std::filesystem::current_path().string();
#endif

    Launcher launcher(root, offset);
    g_launcher = &launcher;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    LauncherRepl repl(launcher);
    repl.run();

    g_launcher = nullptr;
    launcher.cleanup();
    return 0;
}
