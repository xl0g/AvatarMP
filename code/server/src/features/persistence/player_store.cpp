#include "player_store.h"

#include <logging/logger.h>
#include <sqlite3.h>

#include <chrono>
#include <cstring>

namespace AvatarMP::Features::Persistence {
    namespace {
        // Schema version 1. A later version adds columns with ALTER TABLE, never drops data.
        constexpr const char *kSchema = R"(
            CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
            INSERT OR IGNORE INTO meta (key, value) VALUES ('schema', '1');
            CREATE TABLE IF NOT EXISTS players (
                account_id   TEXT PRIMARY KEY,
                nickname     TEXT NOT NULL DEFAULT '',
                discord_id   TEXT NOT NULL DEFAULT '',
                look         BLOB,
                human_look   TEXT NOT NULL DEFAULT '',
                has_position INTEGER NOT NULL DEFAULT 0,
                pos_x        REAL NOT NULL DEFAULT 0,
                pos_y        REAL NOT NULL DEFAULT 0,
                pos_z        REAL NOT NULL DEFAULT 0,
                heading      REAL NOT NULL DEFAULT 0,
                created_at   INTEGER NOT NULL DEFAULT 0,
                last_seen_at INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS players_discord ON players (discord_id);
        )";

        int64_t Now() {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        // A prepared statement, finalized when it goes out of scope.
        struct Statement {
            sqlite3_stmt *stmt = nullptr;
            Statement(sqlite3 *db, const char *sql) {
                if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
                    Framework::Logging::GetLogger("AvatarMP")->error("players.db: {} ({})", sqlite3_errmsg(db), sql);
                    stmt = nullptr;
                }
            }
            ~Statement() {
                sqlite3_finalize(stmt);
            }
            void Text(int i, const std::string &v) {
                sqlite3_bind_text(stmt, i, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
            }
        };

        std::string ColumnText(sqlite3_stmt *stmt, int i) {
            const auto *text = sqlite3_column_text(stmt, i);
            return text ? std::string(reinterpret_cast<const char *>(text), static_cast<size_t>(sqlite3_column_bytes(stmt, i))) : std::string();
        }
    } // namespace

    PlayerStore::~PlayerStore() {
        std::lock_guard lock(_mutex);
        if (_db) {
            sqlite3_close(_db);
            _db = nullptr;
        }
    }

    bool PlayerStore::Exec(const char *sql) {
        char *error = nullptr;
        if (sqlite3_exec(_db, sql, nullptr, nullptr, &error) != SQLITE_OK) {
            Framework::Logging::GetLogger("AvatarMP")->error("players.db: {}", error ? error : "?");
            sqlite3_free(error);
            return false;
        }
        return true;
    }

    bool PlayerStore::Open(const std::string &path) {
        std::lock_guard lock(_mutex);
        if (sqlite3_open(path.c_str(), &_db) != SQLITE_OK) {
            Framework::Logging::GetLogger("AvatarMP")->error("players.db: cannot open {}: {}", path, _db ? sqlite3_errmsg(_db) : "?");
            sqlite3_close(_db);
            _db = nullptr;
            return false;
        }
        sqlite3_busy_timeout(_db, 2000);
        // WAL: a crash of the server mid-write loses at most that write, never the file.
        if (!Exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;") || !Exec(kSchema)) {
            sqlite3_close(_db);
            _db = nullptr;
            return false;
        }
        // Schema 2: the character's identity. Columns added to a schema-1 file, its rows kept.
        {
            bool hasIdentity = false;
            Statement columns(_db, "PRAGMA table_info(players)");
            while (columns.stmt && sqlite3_step(columns.stmt) == SQLITE_ROW) {
                hasIdentity = hasIdentity || ColumnText(columns.stmt, 1) == "first_name";
            }
            if (!hasIdentity && !Exec("ALTER TABLE players ADD COLUMN first_name TEXT NOT NULL DEFAULT '';"
                                      "ALTER TABLE players ADD COLUMN last_name TEXT NOT NULL DEFAULT '';"
                                      "ALTER TABLE players ADD COLUMN age INTEGER NOT NULL DEFAULT 0;"
                                      "ALTER TABLE players ADD COLUMN clan TEXT NOT NULL DEFAULT '';"
                                      "UPDATE meta SET value = '2' WHERE key = 'schema';")) {
                sqlite3_close(_db);
                _db = nullptr;
                return false;
            }
        }
        Statement count(_db, "SELECT COUNT(*) FROM players");
        const int players = count.stmt && sqlite3_step(count.stmt) == SQLITE_ROW ? sqlite3_column_int(count.stmt, 0) : -1;
        Framework::Logging::GetLogger("AvatarMP")->info("players.db: {} ({} players)", path, players);
        return true;
    }

    bool PlayerStore::IsOpen() const {
        std::lock_guard lock(_mutex);
        return _db != nullptr;
    }

    std::optional<StoredPlayer> PlayerStore::Load(const std::string &accountId) {
        std::lock_guard lock(_mutex);
        if (!_db || accountId.empty()) {
            return std::nullopt;
        }
        Statement q(_db, "SELECT nickname, discord_id, look, human_look, has_position, pos_x, pos_y, pos_z, heading, created_at, last_seen_at, first_name, last_name, age, clan FROM players WHERE account_id = ?");
        if (!q.stmt) {
            return std::nullopt;
        }
        q.Text(1, accountId);
        if (sqlite3_step(q.stmt) != SQLITE_ROW) {
            return std::nullopt;
        }
        StoredPlayer p;
        p.accountId = accountId;
        p.nickname  = ColumnText(q.stmt, 0);
        p.discordId = ColumnText(q.stmt, 1);
        if (const void *blob = sqlite3_column_blob(q.stmt, 2)) {
            Shared::Entities::PlayerLook::FromBytes(blob, static_cast<size_t>(sqlite3_column_bytes(q.stmt, 2)), p.look);
        }
        p.humanLook   = ColumnText(q.stmt, 3);
        p.hasPosition = sqlite3_column_int(q.stmt, 4) != 0;
        p.position[0] = static_cast<float>(sqlite3_column_double(q.stmt, 5));
        p.position[1] = static_cast<float>(sqlite3_column_double(q.stmt, 6));
        p.position[2] = static_cast<float>(sqlite3_column_double(q.stmt, 7));
        p.heading     = static_cast<float>(sqlite3_column_double(q.stmt, 8));
        p.createdAt   = sqlite3_column_int64(q.stmt, 9);
        p.lastSeenAt  = sqlite3_column_int64(q.stmt, 10);
        p.firstName   = ColumnText(q.stmt, 11);
        p.lastName    = ColumnText(q.stmt, 12);
        p.age         = sqlite3_column_int(q.stmt, 13);
        p.clan        = ColumnText(q.stmt, 14);
        return p;
    }

    bool PlayerStore::Save(const StoredPlayer &p) {
        std::lock_guard lock(_mutex);
        if (!_db || p.accountId.empty()) {
            return false;
        }
        Statement q(_db, "INSERT INTO players (account_id, nickname, discord_id, look, human_look, has_position, pos_x, pos_y, pos_z, heading, created_at, last_seen_at) "
                         "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12) ON CONFLICT(account_id) DO UPDATE SET nickname = ?2, discord_id = ?3, look = ?4, human_look = ?5, "
                         "has_position = ?6, pos_x = ?7, pos_y = ?8, pos_z = ?9, heading = ?10, last_seen_at = ?12");
        if (!q.stmt) {
            return false;
        }
        const int64_t now = Now();
        q.Text(1, p.accountId);
        q.Text(2, p.nickname);
        q.Text(3, p.discordId);
        if (p.look.known) {
            sqlite3_bind_blob(q.stmt, 4, &p.look, static_cast<int>(sizeof(p.look)), SQLITE_TRANSIENT);
        }
        else {
            sqlite3_bind_null(q.stmt, 4);
        }
        q.Text(5, p.humanLook);
        sqlite3_bind_int(q.stmt, 6, p.hasPosition ? 1 : 0);
        sqlite3_bind_double(q.stmt, 7, p.position[0]);
        sqlite3_bind_double(q.stmt, 8, p.position[1]);
        sqlite3_bind_double(q.stmt, 9, p.position[2]);
        sqlite3_bind_double(q.stmt, 10, p.heading);
        sqlite3_bind_int64(q.stmt, 11, p.createdAt ? p.createdAt : now);
        sqlite3_bind_int64(q.stmt, 12, now);
        return sqlite3_step(q.stmt) == SQLITE_DONE;
    }

    bool PlayerStore::SavePosition(const std::string &accountId, const float position[3], float heading) {
        std::lock_guard lock(_mutex);
        if (!_db || accountId.empty()) {
            return false;
        }
        Statement q(_db, "UPDATE players SET has_position = 1, pos_x = ?2, pos_y = ?3, pos_z = ?4, heading = ?5, last_seen_at = ?6 WHERE account_id = ?1");
        if (!q.stmt) {
            return false;
        }
        q.Text(1, accountId);
        sqlite3_bind_double(q.stmt, 2, position[0]);
        sqlite3_bind_double(q.stmt, 3, position[1]);
        sqlite3_bind_double(q.stmt, 4, position[2]);
        sqlite3_bind_double(q.stmt, 5, heading);
        sqlite3_bind_int64(q.stmt, 6, Now());
        return sqlite3_step(q.stmt) == SQLITE_DONE;
    }

    bool PlayerStore::SaveLook(const std::string &accountId, const Shared::Entities::PlayerLook &look) {
        std::lock_guard lock(_mutex);
        if (!_db || accountId.empty()) {
            return false;
        }
        Statement q(_db, "UPDATE players SET look = ?2, last_seen_at = ?3 WHERE account_id = ?1");
        if (!q.stmt) {
            return false;
        }
        q.Text(1, accountId);
        sqlite3_bind_blob(q.stmt, 2, &look, static_cast<int>(sizeof(look)), SQLITE_TRANSIENT);
        sqlite3_bind_int64(q.stmt, 3, Now());
        return sqlite3_step(q.stmt) == SQLITE_DONE;
    }

    bool PlayerStore::SaveHumanLook(const std::string &accountId, const std::string &humanLook) {
        std::lock_guard lock(_mutex);
        if (!_db || accountId.empty()) {
            return false;
        }
        Statement q(_db, "UPDATE players SET human_look = ?2, last_seen_at = ?3 WHERE account_id = ?1");
        if (!q.stmt) {
            return false;
        }
        q.Text(1, accountId);
        q.Text(2, humanLook);
        sqlite3_bind_int64(q.stmt, 3, Now());
        return sqlite3_step(q.stmt) == SQLITE_DONE;
    }
    bool PlayerStore::SaveIdentity(const std::string &accountId, const std::string &firstName, const std::string &lastName, int age, const std::string &clan) {
        std::lock_guard lock(_mutex);
        if (!_db || accountId.empty()) {
            return false;
        }
        Statement q(_db, "UPDATE players SET first_name = ?2, last_name = ?3, age = ?4, clan = ?5, last_seen_at = ?6 WHERE account_id = ?1");
        if (!q.stmt) {
            return false;
        }
        q.Text(1, accountId);
        q.Text(2, firstName);
        q.Text(3, lastName);
        sqlite3_bind_int(q.stmt, 4, age);
        q.Text(5, clan);
        sqlite3_bind_int64(q.stmt, 6, Now());
        return sqlite3_step(q.stmt) == SQLITE_DONE;
    }
} // namespace AvatarMP::Features::Persistence
