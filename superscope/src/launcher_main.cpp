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
    bool lan = true;
    std::string bind_ip;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--offset") {
            if (i + 1 >= argc || !parse_u32(argv[++i], offset) ||
                offset == std::numeric_limits<uint32_t>::max()) {
                std::cerr << "Invalid --offset value.\n";
                return 1;
            }
        } else if (arg == "--container") {
            lan = false;
        } else if (arg == "--ip") {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for --ip.\n";
                return 1;
            }
            bind_ip = argv[++i];
        } else {
            std::cerr << "Unknown argument: " << arg << "\nUsage: launcher [--offset <uint32>] [--container] [--ip <ipv4>]\n";
            return 1;
        }
    }

#ifdef SS_ROOT_DIR
    std::string root = SS_ROOT_DIR;
#else
    std::string root = std::filesystem::current_path().string();
#endif

    Launcher launcher(root, offset, lan, bind_ip);
    g_launcher = &launcher;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    LauncherRepl repl(launcher);
    repl.run();

    g_launcher = nullptr;
    launcher.cleanup();
    return 0;
}
