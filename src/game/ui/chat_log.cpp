#include "game/ui/chat_log.h"
#include <algorithm>
#include <ctime>
#include <fstream>

float ChatLog::Line::shown(double now) const {
    const double left = std::clamp(1 - (now - at - kStays) / kFades, 0., 1.);
    return float(left * left * (3 - 2 * left));  // the curve of the game is flat at both ends
}

const char* ChatLog::name(Channel channel) {
    constexpr const char* kNames[]{"System", "Match", "Warning", "Error", "Room"};
    return kNames[int(channel)];
}

// One file for every match; past its size it becomes the previous one.
void ChatLog::keepIn(const std::filesystem::path& file) {
    constexpr std::uintmax_t kLarge = 1 << 20;
    std::error_code e;
    if (const auto size = std::filesystem::file_size(file, e); !e && size > kLarge) {
        auto old = file;
        old.replace_extension(L".old.log");
        std::filesystem::rename(file, old, e);
    }
    file_ = file;
}

int ChatLog::say(Channel channel, const std::string& text, double now, bool busy) {
    lines_.push_back({next_++, channel, text, now, busy});
    if (lines_.size() > kMost) lines_.pop_front();
    write(lines_.back());
    return lines_.back().id;
}

void ChatLog::change(int id, Channel channel, const std::string& text, double now, bool busy) {
    const auto l = std::find_if(lines_.begin(), lines_.end(), [&](const Line& x) { return x.id == id; });
    if (!busy) {
        if (l != lines_.end()) lines_.erase(l);
        say(channel, text, now);
    } else if (l != lines_.end()) {
        l->channel = channel;
        l->text = text;
    }
}

void ChatLog::write(const Line& line) const {
    if (file_.empty()) return;
    const std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &t);
    char when[32];
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
    std::ofstream(file_, std::ios::app) << when << " (" << name(line.channel) << ") " << line.text << '\n';
}
