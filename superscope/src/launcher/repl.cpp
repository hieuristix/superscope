#include "launcher/repl.h"
#include <iostream>
#include <string>
#include "launcher/commands.h"

namespace ss {

LauncherRepl::LauncherRepl(Launcher& launcher) : m_launcher(launcher) {}

void LauncherRepl::run() {
    std::cout << "Launcher ready (mode=" << (m_launcher.lan() ? "native" : "container")
              << ", offset=" << m_launcher.offset();
    if (!m_launcher.bind_ip().empty()) std::cout << ", ip=" << m_launcher.bind_ip();
    std::cout << "). Type 'help' for commands.\n> " << std::flush;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream iss(line);
        std::string        tok;
        if (iss >> tok) {
            switch (parse_launcher_command(tok)) {
                case LauncherCmd::Help:
                    print_help();
                    break;
                case LauncherCmd::Up:
                    handle_up(iss);
                    break;
                case LauncherCmd::Down:
                    handle_down(iss);
                    break;
                case LauncherCmd::Quit:
                    return;
                case LauncherCmd::Unknown:
                    std::cout << "Unknown command '" << tok << "'. Type 'help'.\n";
                    break;
            }
        }
        std::cout << "> " << std::flush;
    }
}

void LauncherRepl::print_help() const {
    for (const auto& c : kLauncherCommands)
        std::cout << "  " << c.usage << "  -  " << c.desc << "\n";
}

void LauncherRepl::handle_up(std::istringstream& iss) {
    std::string arg, extra;
    uint32_t    num = 0;
    if (!(iss >> arg) || (iss >> extra) || !parse_u32(arg, num) || num == 0) {
        std::cout << "Invalid request. Usage: up <num> (positive uint32)\n";
        return;
    }

    auto spawned = m_launcher.up(num);
    std::cout << "Spawned " << spawned.size() << " satellite(s)";
    if (!spawned.empty()) {
        std::cout << " (ids:";
        for (size_t i = 0; i < spawned.size(); ++i)
            std::cout << (i == 0 ? " " : ", ") << spawned[i];
        std::cout << ")";
    }
    std::cout << ". Total running: " << m_launcher.count() << "\n";
}

void LauncherRepl::handle_down(std::istringstream& iss) {
    std::string arg;
    if (!(iss >> arg)) {
        std::cout << "Invalid request. Usage: down <id> | down leader | down random <num>\n";
        return;
    }

    if (arg == "leader") {
        std::string extra;
        if (iss >> extra) {
            std::cout << "Invalid request. Usage: down leader\n";
            return;
        }
        if (m_launcher.count() == 0) {
            std::cout << "Rejected: no running containers.\n";
            return;
        }
        uint32_t id = m_launcher.down_leader();
        if (id != 0)
            std::cout << "Killed leader sat-" << id << ". Total running: " << m_launcher.count()
                      << "\n";
        else
            std::cout << "Failed to kill leader container.\n";
        return;
    }

    if (arg == "random") {
        std::string num_str, extra;
        uint32_t    num = 0;
        if (!(iss >> num_str) || (iss >> extra) || !parse_u32(num_str, num) || num == 0) {
            std::cout << "Invalid request. Usage: down random <num> (positive uint32)\n";
            return;
        }
        if (num > m_launcher.count()) {
            std::cout << "Rejected: cannot kill " << num << " container(s), only "
                      << m_launcher.count() << " running.\n";
            return;
        }
        auto killed = m_launcher.down_random(num);
        std::cout << "Killed " << killed.size() << " random satellite(s)";
        if (!killed.empty()) {
            std::cout << " (ids:";
            for (size_t i = 0; i < killed.size(); ++i)
                std::cout << (i == 0 ? " " : ", ") << killed[i];
            std::cout << ")";
        }
        std::cout << ". Total running: " << m_launcher.count() << "\n";
        return;
    }

    std::string extra;
    uint32_t    id = 0;
    if ((iss >> extra) || !parse_u32(arg, id)) {
        std::cout << "Invalid request. Usage: down <id> | down leader | down random <num>\n";
        return;
    }
    if (!m_launcher.has(id)) {
        std::cout << "Rejected: sat-" << id << " is not running.\n";
        return;
    }
    if (m_launcher.down(id))
        std::cout << "Killed sat-" << id << ". Total running: " << m_launcher.count() << "\n";
    else
        std::cout << "Failed to kill sat-" << id << ".\n";
}

}  // namespace ss
