#pragma once
#include <sstream>
#include "launcher.h"

namespace ss {

// interactive command parser and output loop backed by a Launcher instance
struct LauncherRepl {
    // attach repl to an existing launcher
    explicit LauncherRepl(Launcher& launcher);

    // read, parse, and dispatch commands from stdin until quit or eof
    void run();

 private:
    // print all supported commands and their usage
    void print_help() const;

    // validate and execute `up <num>`
    void handle_up(std::istringstream& iss);

    // validate and execute `down <id> | leader | random <num>`
    void handle_down(std::istringstream& iss);

    // underlying container launcher
    Launcher& m_launcher;
};

}  // namespace ss
