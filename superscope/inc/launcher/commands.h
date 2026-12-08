#pragma once
#include <charconv>
#include <cstdint>
#include <string>

namespace ss {

// supported interactive commands in the launcher repl
enum class LauncherCmd {
    Help,
    Up,
    Down,
    Quit,
    Unknown,
};

// metadata describing one launcher repl command
struct LauncherCmdSpec {
    LauncherCmd id;

    // primary command keyword
    const char* name;

    // syntax hint printed by help
    const char* usage;

    // short description of what the command does
    const char* desc;
};

// master list of all commands exposed in the launcher repl
static constexpr LauncherCmdSpec kLauncherCommands[] = {
    {LauncherCmd::Help, "help", "help",               "List available commands"},
    {LauncherCmd::Up,   "up",   "up <num>",           "Spawn <num> new satellite containers"},
    {LauncherCmd::Down, "down", "down <id>",          "Kill satellite container with <id>"},
    {LauncherCmd::Down, "down", "down leader",        "Kill the leader (highest-id) container"},
    {LauncherCmd::Down, "down", "down random <num>",  "Kill <num> random satellite containers"},
    {LauncherCmd::Quit, "quit", "quit",               "Kill all containers and exit"},
};

// map a typed command word to its LauncherCmd enum value
inline LauncherCmd parse_launcher_command(const std::string& tok) {
    if (tok == "help" || tok == "?") return LauncherCmd::Help;
    if (tok == "up")                 return LauncherCmd::Up;
    if (tok == "down")               return LauncherCmd::Down;
    if (tok == "quit" || tok == "exit" || tok == "q") return LauncherCmd::Quit;
    return LauncherCmd::Unknown;
}

// strictly parse a base-10 unsigned 32-bit integer (rejects signs, trailing chars, overflow)
inline bool parse_u32(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '+' || s[0] == '-') return false;
    uint32_t    val  = 0;
    const char* beg  = s.data();
    const char* end  = s.data() + s.size();
    auto [ptr, ec]   = std::from_chars(beg, end, val);
    if (ec != std::errc{} || ptr != end) return false;
    out = val;
    return true;
}

}  // namespace ss
