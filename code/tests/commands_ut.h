#pragma once

#include "features/commands/command_parse.h"

#include <glm/gtc/constants.hpp>

// CommandsModule's parsing: test command lines, console names, player names, headings.
MODULE(commands_parse, {
    using namespace AvatarMP::Features::Commands::Parse;

    IT("splits a line into its word and arguments", {
        const Line line = SplitLine("  tp  10 -20.5\t30  ");
        EQUALS(line.word, std::string("tp"));
        EQUALS(line.args.size(), size_t(3));
        EQUALS(line.args[1], std::string("-20.5"));
        const Line empty = SplitLine("   ");
        CHECK(empty.word.empty());
        CHECK(empty.args.empty());
    });

    IT("takes the console's leading slash off", {
        EQUALS(ConsoleName("/time"), std::string("time"));
        EQUALS(ConsoleName("time"), std::string("time"));
        EQUALS(ConsoleName("/"), std::string());
        EQUALS(ConsoleName(""), std::string());
    });

    IT("matches a player by a name or its start, case ignored", {
        CHECK(NameMatches("Neytiri", "ney"));
        CHECK(NameMatches("Neytiri", "NEYTIRI"));
        CHECK(NameMatches("Neytiri", ""));
        CHECK_NOT(NameMatches("Neytiri", "tiri"));
        CHECK_NOT(NameMatches("Ney", "Neytiri"));
    });

    IT("reads the heading of a rotation about +y", {
        NEAR(HeadingOf(glm::identity<glm::quat>()), 0.0f, 1e-6);
        const float quarter = glm::half_pi<float>();
        NEAR(HeadingOf(glm::angleAxis(quarter, glm::vec3(0.0f, 1.0f, 0.0f))), quarter, 1e-5);
        NEAR(HeadingOf(glm::angleAxis(-2.0f, glm::vec3(0.0f, 1.0f, 0.0f))), -2.0f, 1e-5);
        // A tilt about x does not turn the heading.
        NEAR(HeadingOf(glm::angleAxis(0.3f, glm::vec3(1.0f, 0.0f, 0.0f))), 0.0f, 1e-5);
    });
})
