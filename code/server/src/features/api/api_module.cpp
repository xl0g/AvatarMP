#include "api_module.h"

#include "core/server.h"
#include "features/player/player_module.h"

#include <http/webserver.h>
#include <httplib.h>
#include <logging/logger.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace AvatarMP::Features::Api {
    namespace {
        // Per source IP: kReportsPerIp in kReportWindow; from everyone: kReportsAll in kReportWindowAll.
        // Behind a TCP tunnel (playit.gg) every request comes from the tunnel agent's address, so the
        // per-IP budget is then shared by all players. The players' own IPs are not used: their UDP
        // address through a tunnel is not the one the report comes from either.
        constexpr size_t kReportsPerIp                  = 3;
        constexpr std::chrono::minutes kReportWindow    = std::chrono::minutes(10);
        constexpr size_t kReportsAll                    = 60;
        constexpr std::chrono::minutes kReportWindowAll = std::chrono::minutes(60);

        bool SameToken(const std::string &a, const std::string &b) {
            unsigned char diff = a.size() == b.size() ? 0 : 1;
            for (size_t i = 0; i < a.size(); ++i) {
                diff |= static_cast<unsigned char>(a[i] ^ (i < b.size() ? b[i] : 0));
            }
            return diff == 0;
        }
    } // namespace

    bool ApiModule::AllowReport(const std::string &ip) {
        const auto now = std::chrono::steady_clock::now();
        while (!_reportsAll.empty() && now - _reportsAll.front() > kReportWindowAll) {
            _reportsAll.pop_front();
        }
        for (auto it = _reportsByIp.begin(); it != _reportsByIp.end();) {
            auto &times = it->second;
            while (!times.empty() && now - times.front() > kReportWindow) {
                times.pop_front();
            }
            it = times.empty() ? _reportsByIp.erase(it) : std::next(it);
        }
        auto &times = _reportsByIp[ip];
        if (times.size() >= kReportsPerIp || _reportsAll.size() >= kReportsAll) {
            if (times.empty()) {
                _reportsByIp.erase(ip);
            }
            return false;
        }
        times.push_back(now);
        _reportsAll.push_back(now);
        return true;
    }

    ApiModule::ApiModule(Server &server, Player::PlayerModule &player): _server(server), _player(player) {}

    void ApiModule::RegisterEndpoints() {
        // The launcher's server list asks each server who is on (GET /avatarmp).
        if (auto *web = _server.GetWebserver()) {
            const int maxPlayers = _server.GetOptions().maxPlayers;
            web->RegisterRequest("/avatarmp", [this, maxPlayers](const httplib::Request &, httplib::Response &res) {
                nlohmann::json root;
                {
                    const auto players = _player.PlayersOnline();
                    root["players"]    = players.size();
                    root["names"]      = players;
                }
                root["max_players"] = maxPlayers;
                res.set_header("Access-Control-Allow-Origin", "*");
                res.set_content(root.dump(), "application/json");
                res.status = 200;
            });
            // Tests run from this machine (scripts, never players): bot commands and bot items. With
            // AVATARMP_TEST_TOKEN set (a reverse proxy would make every request look local), the
            // request must also carry it in X-AvatarMP-Test-Token.
            const char *tokenEnv    = std::getenv("AVATARMP_TEST_TOKEN");
            const std::string token = tokenEnv ? tokenEnv : "";
            web->RegisterPostRequest("/avatarmp/test", [this, token](const httplib::Request &req, httplib::Response &res, const httplib::ContentReader &reader) {
                std::string body;
                reader([&body](const char *data, size_t length) {
                    if (body.size() < 64 * 1024) {
                        body.append(data, length);
                    }
                    return true;
                });
                if (req.remote_addr != "127.0.0.1" && req.remote_addr != "::1") {
                    res.status = 403;
                    return;
                }
                if (!token.empty() && !SameToken(req.get_header_value("X-AvatarMP-Test-Token"), token)) {
                    res.status = 403;
                    return;
                }
                std::istringstream lines(body);
                std::lock_guard lock(_testMutex);
                for (std::string line; std::getline(lines, line);) {
                    if (!line.empty()) {
                        _testCommands.push_back(line);
                    }
                }
                res.set_content("ok", "text/plain");
                res.status = 200;
            });
            // The launcher sends the mod's trace of a session when the game closes (crash or not),
            // if its player turned reports on, or on its "Send logs" button: kept in reports/ beside
            // the server, the newest 200, each cut to 2 MB. Unauthenticated, so rate limited.
            web->RegisterPostRequest("/avatarmp/report", [this](const httplib::Request &req, httplib::Response &res, const httplib::ContentReader &reader) {
                constexpr size_t kMaxReport = 2u << 20;
                bool allowed = false;
                {
                    std::lock_guard lock(_reportsMutex);
                    allowed = AllowReport(req.remote_addr);
                }
                if (!allowed) {
                    reader([](const char *, size_t) {
                        return true;
                    });
                    Framework::Logging::GetLogger("AvatarMP")->warn("report from {} refused: too many reports", req.remote_addr);
                    res.set_content("too many reports", "text/plain");
                    res.status = 429;
                    return;
                }
                std::string body;
                reader([&body](const char *data, size_t length) {
                    if (body.size() < kMaxReport) {
                        body.append(data, std::min(length, kMaxReport - body.size()));
                    }
                    return true;
                });
                std::string name = req.has_param("name") ? req.get_param_value("name") : "player";
                name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char c) {
                    return !std::isalnum(c) && c != '-' && c != '_';
                }), name.end());
                if (name.empty()) {
                    name = "player";
                }
                name.resize(std::min<size_t>(name.size(), 24));
                const std::string kind = req.has_param("crash") && req.get_param_value("crash") == "1" ? "crash" : "session";

                std::lock_guard lock(_reportsMutex);
                std::error_code error;
                const std::filesystem::path folder = "reports";
                std::filesystem::create_directories(folder, error);
                const std::time_t now = std::time(nullptr);
                std::tm local {};
#ifdef _WIN32
                localtime_s(&local, &now);
#else
                localtime_r(&now, &local);
#endif
                char stamp[32];
                std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
                const auto file = folder / (std::string(stamp) + "_" + kind + "_" + name + ".log");
                std::ofstream(file, std::ios::binary) << body;
                Framework::Logging::GetLogger("AvatarMP")->info("{} report from {} ({} bytes): {}", kind, name, body.size(), file.string());

                std::vector<std::filesystem::path> reports;
                for (const auto &entry : std::filesystem::directory_iterator(folder, error)) {
                    reports.push_back(entry.path());
                }
                if (reports.size() > 200) {
                    std::sort(reports.begin(), reports.end());
                    for (size_t i = 0; i + 200 < reports.size(); ++i) {
                        std::filesystem::remove(reports[i], error);
                    }
                }
                res.set_content("ok", "text/plain");
                res.status = 200;
            });
        }
    }

    std::vector<std::string> ApiModule::TakeTestCommands() {
        std::vector<std::string> commands;
        {
            std::lock_guard lock(_testMutex);
            commands.swap(_testCommands);
        }
        return commands;
    }
} // namespace AvatarMP::Features::Api
