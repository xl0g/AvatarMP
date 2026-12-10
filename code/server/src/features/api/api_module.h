#pragma once

#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Player {
    class PlayerModule;
}

namespace AvatarMP::Features::Api {
    // The HTTP API, served on the game port (main.cpp): GET /avatarmp for the launcher's server list,
    // POST /avatarmp/report for the launcher's session traces (opt-in on the player's side, rate
    // limited per IP here), POST /avatarmp/test for test scripts on this machine (and, when the
    // environment variable AVATARMP_TEST_TOKEN is set, only with that token in
    // X-AvatarMP-Test-Token).
    //
    // Threads: the endpoints run on the webserver's threads. They read the player list through
    // PlayerModule's lock and only queue test commands, which the tick thread takes
    // (TakeTestCommands) and runs (features/commands).
    class ApiModule final {
      public:
        ApiModule(Server &server, Player::PlayerModule &player);

        ApiModule(const ApiModule &)            = delete;
        ApiModule &operator=(const ApiModule &) = delete;

        void RegisterEndpoints();

        // Tick thread: the test lines received since the last call, in order.
        std::vector<std::string> TakeTestCommands();

      private:
        Server &_server;
        Player::PlayerModule &_player;

        // Test control from this machine only (POST /avatarmp/test): commands run on the next update.
        std::mutex _testMutex;
        std::vector<std::string> _testCommands;
        // One report written at a time (the folder is pruned after each).
        std::mutex _reportsMutex;
        // Reports accepted lately, per source IP and in all (under _reportsMutex): spam must not
        // evict the genuine reports from the folder.
        std::map<std::string, std::deque<std::chrono::steady_clock::time_point>> _reportsByIp;
        std::deque<std::chrono::steady_clock::time_point> _reportsAll;
        bool AllowReport(const std::string &ip);
    };
} // namespace AvatarMP::Features::Api
