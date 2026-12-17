#include <utils/safe_win32.h>

#include "notifications.h"

#include "local_player.h"

#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/guard.h"
#include "sdk/notifications.h"
#include "sdk/world.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        using Bucket = SDK::C_NotificationManager::Bucket;

        // docs/re/hud_popups.md 5.1 and 5.3.
        constexpr const char *kEvents[] {"Default", "SimpleMessage", "Discovery", "MissionNoteFound", "MissionStarted", "MissionCompleted", "RepeatableMissionFailed", "QuestRestarted",
            "MissionNextToSelect", "MissionObjectiveStarted", "MissionObjectiveCompleted", "MissionObjectiveFailed", "LandmarkReward", "LandmarkEntered", "RecipeUnlocked",
            "CodexEntryUnlocked", "CodexEntryUpdated", "CodexEntryCompleted", "CollectibleCollected", "MissionGaugeStarted", "MissionGaugeCompleted", "BiomeDiscovered",
            "TradeRequestPending", "TradeRequestDeclined", "ScanCompleted", "QuestTracked", "DisharmonyWarning", "Focus", "SongcordBeadUnlocked", "FestivalStarted", "FestivalEnded",
            "FestivalChallengeExpired", "OpenWorldActivityDiscovered", "OpenWorldActivityCompleted", "RegionDiscovered", "ClanJoinedResistance", "HealthIncrease",
            "SkillPointIncrease", "MapReferenceReward", "ItemSlotUnlocked", "JournalEntryCharacterUnlocked", "JournalEntryCharacterUpdated", "JournalEntryWorldKnowledgeUnlocked",
            "JournalEntryWorldKnowledgeUpdated", "FlyZoneUnlocked", "ApexSkillUnlocked", "FieldLabActivated", "DirehorseRaceStarted", "DirehorseRaceTimeAdded",
            "DirehorseRaceCompleted", "ConvoyCompleted", "JournalCompletionReward", "MuralDiscovered"};
        constexpr const char *kLogs[] {"Default", "SimpleMessage", "ServerPoorConnection", "ServerShutdown", "ItemReceived", "ItemRemoved", "GroupLeaderChanged", "EnteredSafeZone",
            "CurrencyObtained", "AmmunitionObtained", "CurrencyMax", "FestivalWeeklyRewardReady", "VanityItemGranted", "PouchFull"};
        constexpr const char *kBucketNames[] {"event", "critical", "log"};

        using Key = std::pair<int, uint32_t>; // bucket, type
        // Off while the HUD is hidden (issue #2).
        constexpr Key kHudPopups[] {{Bucket::Event, 14}, {Bucket::Event, 37}, {Bucket::Log, 4}, {Bucket::Log, 5}};

        std::mutex gMutex;
        std::map<Key, bool> gWanted;     // scripts: false = off; true = the game's own
        std::map<Key, uint8_t> gOriginal; // the game's value before we first wrote it
        bool gHudHidden = false;
        uintptr_t gManager = 0;           // the manager the originals were read from

        std::string Lower(std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        std::string NameOf(const Key &key) {
            if (key.first == Bucket::Event && key.second < std::size(kEvents)) {
                return kEvents[key.second];
            }
            if (key.first == Bucket::Log && key.second < std::size(kLogs)) {
                return std::string("log:") + kLogs[key.second];
            }
            return std::string(kBucketNames[key.first]) + ":" + std::to_string(key.second);
        }

        bool Resolve(const std::string &name, Key *key) {
            std::string text = Lower(name);
            int bucket       = -1;
            if (const size_t colon = text.find(':'); colon != std::string::npos) {
                const std::string prefix = text.substr(0, colon);
                for (int b = 0; b < 3; ++b) {
                    bucket = prefix == kBucketNames[b] ? b : bucket;
                }
                if (bucket < 0) {
                    return false;
                }
                text = text.substr(colon + 1);
            }
            if (!text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); })) {
                if (bucket < 0) {
                    return false;
                }
                *key = {bucket, static_cast<uint32_t>(std::strtoul(text.c_str(), nullptr, 10))};
                return key->second < 256;
            }
            auto find = [&](const char *const *names, size_t count, int b) {
                for (size_t i = 0; i < count; ++i) {
                    if (Lower(names[i]) == text) {
                        *key = {b, static_cast<uint32_t>(i)};
                        return true;
                    }
                }
                return false;
            };
            return ((bucket < 0 || bucket == Bucket::Event) && find(kEvents, std::size(kEvents), Bucket::Event)) || ((bucket < 0 || bucket == Bucket::Log) && find(kLogs, std::size(kLogs), Bucket::Log));
        }

        SDK::C_NotificationManager *Manager() {
            LocalPlayerState local;
            if (!ReadLocalPlayer(local) || !local.entity) {
                return nullptr;
            }
            SDK::C_NotificationManager *manager = nullptr;
            SDK::Try([&] {
                const uintptr_t world = SDK::C_Agent::From(local.entity)->GetWorld();
                manager               = world ? SDK::At<SDK::C_World>(world)->GetNotifications() : nullptr;
            });
            return manager;
        }

        // gMutex held: what each touched type should be (nullopt-like -1: the game's own).
        std::map<Key, int> Effective() {
            std::map<Key, int> out;
            for (const auto &[key, enabled] : gWanted) {
                out[key] = enabled ? -1 : 0;
            }
            if (gHudHidden) {
                for (const Key &key : kHudPopups) {
                    out[key] = 0;
                }
            }
            for (const auto &[key, original] : gOriginal) {
                out.try_emplace(key, -1); // touched before: given back
            }
            return out;
        }
    } // namespace

    bool SetNotificationEnabled(const std::string &name, bool enabled) {
        Key key;
        if (!Resolve(name, &key)) {
            return false;
        }
        std::lock_guard lock(gMutex);
        gWanted[key] = enabled;
        return true;
    }

    void SetNotificationsHiddenWithHud(bool hidden) {
        std::lock_guard lock(gMutex);
        gHudHidden = hidden;
    }

    std::vector<std::string> NotificationsInfo() {
        std::vector<std::string> lines;
        SDK::C_NotificationManager *manager = Manager();
        std::lock_guard lock(gMutex);
        lines.push_back(std::string("manager ") + (manager ? "found" : "not found (world not loaded)") + (gHudHidden ? ", HUD hidden: its popups off" : ""));
        for (const auto &[key, wanted] : Effective()) {
            int now = -1;
            if (manager) {
                SDK::Try([&] {
                    if (const SDK::C_NotificationSettings *settings = manager->GetSettings(key.first, key.second)) {
                        now = settings->IsEnabled() ? 1 : 0;
                    }
                });
            }
            const auto original = gOriginal.find(key);
            lines.push_back(NameOf(key) + ": " + (wanted == 0 ? "off" : "the game's") + ", now " + (now < 0 ? "?" : now ? "on" : "off") +
                            (original != gOriginal.end() ? std::string(", game's own ") + (original->second ? "on" : "off") : std::string()));
        }
        return lines;
    }

    void NotificationsFrame() {
        std::lock_guard lock(gMutex);
        if (gWanted.empty() && !gHudHidden && gOriginal.empty()) {
            return;
        }
        static ULONGLONG checkedAt = 0;
        const ULONGLONG now        = GetTickCount64();
        if (now - checkedAt < 250) {
            return;
        }
        checkedAt                           = now;
        SDK::C_NotificationManager *manager = Manager();
        if (!manager) {
            return;
        }
        if (SDK::AddressOf(manager) != gManager) {
            // Another world (a new client world after a load): its settings start as the game's.
            gManager = SDK::AddressOf(manager);
            gOriginal.clear();
        }
        for (const auto &[key, wanted] : Effective()) {
            SDK::C_NotificationSettings *settings = nullptr;
            bool current                          = false;
            if (!SDK::Try([&] {
                    settings = manager->GetSettings(key.first, key.second);
                    current  = settings && settings->IsEnabled();
                }) ||
                !settings) {
                continue;
            }
            if (wanted == 0) {
                gOriginal.try_emplace(key, current ? 1 : 0);
                if (current) {
                    SDK::Try([&] { settings->SetEnabled(false); });
                }
            }
            else if (const auto original = gOriginal.find(key); original != gOriginal.end() && (original->second != 0) != current) {
                const bool back = original->second != 0;
                SDK::Try([&] { settings->SetEnabled(back); });
            }
        }
        // Given back: forgotten.
        for (auto it = gOriginal.begin(); it != gOriginal.end();) {
            const auto wanted = gWanted.find(it->first);
            const bool hud    = gHudHidden && std::find(std::begin(kHudPopups), std::end(kHudPopups), it->first) != std::end(kHudPopups);
            it                = (!hud && (wanted == gWanted.end() || wanted->second)) ? gOriginal.erase(it) : std::next(it);
        }
    }
} // namespace AvatarMP::Game
