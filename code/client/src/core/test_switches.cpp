#include <utils/safe_win32.h>

#include "test_switches.h"

#include "crash.h"
#include "project_path.h"
#include "trace.h"

#include <fstream>
#include <sstream>
#include <string>

namespace AvatarMP::Core::TestSwitches {
    namespace {
        ULONGLONG gPolledAt = 0;
        std::string gLast;

        void Set(std::atomic_bool &value, const std::string &name, bool wanted) {
            if (value.exchange(wanted) != wanted) {
                Trace("switch: %s %s", name.c_str(), wanted ? "on" : "off");
            }
        }
    } // namespace

    void Poll() {
        const ULONGLONG now = GetTickCount64();
        if (now - gPolledAt < 1000) {
            return;
        }
        gPolledAt = now;
        std::ifstream in(gProjectPath + "\\switches.txt");
        std::stringstream text;
        if (in) {
            text << in.rdbuf();
        }
        if (text.str() == gLast) {
            return;
        }
        gLast = text.str();
        bool mountCopy = true, riderCopy = true, extraBlocks = true, rideResample = true, movementFeed = true, worldSpawning = true, instantTeleport = false, strict = false, webUi = false;
        std::istringstream lines(gLast);
        std::string name;
        int value = 1;
        while (lines >> name >> value) {
            if (name == "mount_anim_copy") {
                mountCopy = value != 0;
            }
            else if (name == "rider_anim_copy") {
                riderCopy = value != 0;
            }
            else if (name == "extra_blocks") {
                extraBlocks = value != 0;
            }
            else if (name == "ride_resample") {
                rideResample = value != 0;
            }
            else if (name == "movement_feed") {
                movementFeed = value != 0;
            }
            else if (name == "world_spawning") {
                worldSpawning = value != 0;
            }
            else if (name == "instant_teleport") {
                instantTeleport = value != 0;
            }
            else if (name == "strict") {
                strict = value != 0;
            }
            else if (name == "web_ui") {
                webUi = value != 0;
            }
        }
        Set(gMountAnimCopy, "mount_anim_copy", mountCopy);
        Set(gInstantTeleport, "instant_teleport", instantTeleport);
        Set(gRiderAnimCopy, "rider_anim_copy", riderCopy);
        Set(gExtraBlocks, "extra_blocks", extraBlocks);
        Set(gRideResample, "ride_resample", rideResample);
        Set(gMovementFeed, "movement_feed", movementFeed);
        Set(gWorldSpawning, "world_spawning", worldSpawning);
        Set(gStrict, "strict", strict);
        Set(gWebUi, "web_ui", webUi);
        SetStrictMode(strict); // the filter is the core's (each load of the game module reads the file anew)
    }
} // namespace AvatarMP::Core::TestSwitches
