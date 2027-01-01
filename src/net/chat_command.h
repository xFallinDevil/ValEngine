// Pure chat command parser for private rooms: /host, /join, /leave, /code, /name, /players, /mode, /team, /restart, /help.
#pragma once
#include <cstdint>
#include <string>

namespace net {

enum class ChatCmdKind {
    None,     // Plain chat message (does not start with '/')
    Unknown,  // Starts with '/' but unrecognized
    Host,     // /host [port]
    Join,     // /join <code|ip[:port]>
    Leave,    // /leave
    Code,     // /code
    Name,     // /name <nickname>
    Players,  // /players
    Mode,     // /mode <freeroam|dm|duel>
    Team,     // /team <a|b>
    Restart,  // /restart
    Help,     // /help
};

struct ChatCommand {
    ChatCmdKind kind = ChatCmdKind::None;
    std::string arg;       // primary argument (target, nickname, message text, or unknown command name)
    uint16_t port = 27777; // for /host
    bool portValid = true;
};

ChatCommand parseChatCommand(const std::string& raw);

}  // namespace net
