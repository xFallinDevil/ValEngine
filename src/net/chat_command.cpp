#include "net/chat_command.h"
#include "net/room_code.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace net {
namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

ChatCommand parseChatCommand(const std::string& raw) {
    const std::string s = trim(raw);
    if (s.empty()) return {};
    if (s[0] != '/') return {ChatCmdKind::None, s};

    size_t sp = 1;
    while (sp < s.size() && !std::isspace(static_cast<unsigned char>(s[sp]))) sp++;
    const std::string cmd = lower(s.substr(1, sp - 1));
    const std::string rest = trim(sp < s.size() ? s.substr(sp) : "");

    if (cmd == "host" || cmd == "create") {
        ChatCommand out{ChatCmdKind::Host, rest, kDefaultPort, true};
        if (!rest.empty()) {
            const bool digits = std::all_of(rest.begin(), rest.end(), [](unsigned char c) { return std::isdigit(c); });
            const unsigned long p = digits ? std::strtoul(rest.c_str(), nullptr, 10) : 0;
            if (!digits || p == 0 || p > 65535) out.portValid = false;
            else out.port = uint16_t(p);
        }
        return out;
    }
    if (cmd == "join" || cmd == "connect") return {ChatCmdKind::Join, rest};
    if (cmd == "leave" || cmd == "disconnect" || cmd == "stop") return {ChatCmdKind::Leave, rest};
    if (cmd == "code" || cmd == "room") return {ChatCmdKind::Code, rest};
    if (cmd == "name" || cmd == "nick") return {ChatCmdKind::Name, rest};
    if (cmd == "players" || cmd == "who" || cmd == "list") return {ChatCmdKind::Players, rest};
    if (cmd == "mode" || cmd == "gamemode") return {ChatCmdKind::Mode, lower(rest)};
    if (cmd == "team" || cmd == "side") return {ChatCmdKind::Team, lower(rest)};
    if (cmd == "restart" || cmd == "reset") return {ChatCmdKind::Restart, rest};
    if (cmd == "help" || cmd == "?") return {ChatCmdKind::Help, rest};
    return {ChatCmdKind::Unknown, cmd};
}

}  // namespace net
