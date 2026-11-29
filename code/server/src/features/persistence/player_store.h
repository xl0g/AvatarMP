#pragma once

#include "shared/features/player/player_data.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

struct sqlite3;

namespace AvatarMP::Features::Persistence {
    // What the server keeps of a player between sessions, by account (the Framework's proven account
    // id: the connection request is signed with the client's account key).
    struct StoredPlayer {
        std::string accountId;
        std::string nickname;  // the last one used
        std::string discordId; // linked through Discord's OAuth (verified), empty until then
        Shared::Entities::PlayerLook look;
        std::string humanLook; // the human's parts (F8 Human), one per line; empty: a Na'vi
        // Who the character is (the creator's identity step); empty / 0 until chosen.
        std::string firstName;
        std::string lastName;
        int age = 0;
        std::string clan;
        bool hasPosition = false;
        float position[3] {};
        float heading      = 0.0f;
        int64_t createdAt  = 0; // unix seconds
        int64_t lastSeenAt = 0;
    };

    // players.db (SQLite) beside the server. Any thread: one connection behind a mutex.
    class PlayerStore final {
      public:
        PlayerStore() = default;
        ~PlayerStore();

        PlayerStore(const PlayerStore &)            = delete;
        PlayerStore &operator=(const PlayerStore &) = delete;

        bool Open(const std::string &path);
        bool IsOpen() const;

        std::optional<StoredPlayer> Load(const std::string &accountId);
        // Insert or replace the whole record.
        bool Save(const StoredPlayer &player);
        // Only what changes often.
        bool SavePosition(const std::string &accountId, const float position[3], float heading);
        bool SaveLook(const std::string &accountId, const Shared::Entities::PlayerLook &look);
        bool SaveHumanLook(const std::string &accountId, const std::string &humanLook);
        bool SaveIdentity(const std::string &accountId, const std::string &firstName, const std::string &lastName, int age, const std::string &clan);

      private:
        bool Exec(const char *sql);

        mutable std::mutex _mutex;
        sqlite3 *_db = nullptr;
    };
} // namespace AvatarMP::Features::Persistence
