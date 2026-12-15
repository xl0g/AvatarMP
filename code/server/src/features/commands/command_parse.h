#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

// The pure parts of CommandsModule: splitting a command line, matching a player by a name or its
// start, and the heading of a pose. Tested in AvatarMPTests (code/tests/commands_ut.h).
namespace AvatarMP::Features::Commands::Parse {
    // A line of words split at whitespace: the first one, then the rest.
    struct Line {
        std::string word;
        std::vector<std::string> args;
    };

    inline Line SplitLine(const std::string &text) {
        Line line;
        std::istringstream in(text);
        in >> line.word;
        for (std::string arg; in >> arg;) {
            line.args.push_back(arg);
        }
        return line;
    }

    // The console's command without its leading '/' ("" when nothing is left).
    inline std::string ConsoleName(const std::string &command) {
        return !command.empty() && command[0] == '/' ? command.substr(1) : command;
    }

    inline std::string Lower(std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return text;
    }

    // A nickname named by `wanted`: the name or its start, letter case ignored.
    inline bool NameMatches(const std::string &nickname, const std::string &wanted) {
        return Lower(nickname).rfind(Lower(wanted), 0) == 0;
    }

    // The yaw of a rotation (radians, about +y; 0 faces +z).
    inline float HeadingOf(const glm::quat &q) {
        return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    }
} // namespace AvatarMP::Features::Commands::Parse
