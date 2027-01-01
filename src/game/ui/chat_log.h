// What ValEngine has to say to whoever plays: what is being read, how a round went, what failed. The chat of the game shows it
// (GameHud::drawChat) and a text file keeps it. Only rules: no video, sound or window.
#pragma once
#include <deque>
#include <filesystem>
#include <string>

class ChatLog {
public:
    enum class Channel { System, Match, Warning, Error, Room };
    static constexpr size_t kMost = 300;  // as the chat of the game
    static constexpr double kStays = 4, kFades = .5;  // seconds on the screen with the chat closed: FadeOut of ChatMessageV2

    struct Line {
        int id = 0;
        Channel channel = Channel::System;
        std::string text;
        double at = 0;  // when it came
        bool busy = false;  // still going on
        float shown(double now) const;  // with the chat closed, from 0 to 1
    };

    void keepIn(const std::filesystem::path& file);  // from here on, adds every line to this file
    int say(Channel channel, const std::string& text, double now, bool busy = false);
    // Other words for what goes on, without showing it again. When it ends it is a new message, at the end, and goes to the file.
    void change(int id, Channel channel, const std::string& text, double now, bool busy);
    const std::deque<Line>& lines() const { return lines_; }  // the oldest first
    int last() const { return next_ - 1; }  // id of the newest one; 0 without any
    static const char* name(Channel channel);
private:
    void write(const Line& line) const;
    std::deque<Line> lines_;
    std::filesystem::path file_;
    int next_ = 1;
};
