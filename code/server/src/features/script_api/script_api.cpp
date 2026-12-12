#include "script_api.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"
#include "features/world/world_module.h"
#include "shared/features/player/player_entity.h"
#include "shared/features/world/world_prop_entity.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/player_action.h"
#include "shared/rpc/script_command.h"

#include <integrations/server/scripting/module.h>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>
#include <scripting/engine_scope.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace AvatarMP::Features::ScriptApi {
    namespace {
        using Clock = std::chrono::steady_clock;

        Server *gServer                      = nullptr;
        Features::World::WorldModule *gWorld = nullptr;

        // How long after a hit its attacker is the killer of a death.
        constexpr double kKillCredit = 15.0;
        constexpr float kKillAmount  = 1.0e6f;

        struct Hit {
            uint64_t attacker = 0;
            std::string weapon;
            Clock::time_point at {};
        };
        enum class Life : uint8_t { Unknown, Alive, Dead };
        struct Zone {
            bool sphere = true;
            float a[3] {}; // centre, or min corner
            float b[3] {}; // radius in b[0], or max corner
            std::set<uint64_t> inside;
        };
        struct PendingDamage {
            uint64_t player = 0;
            float amount    = 0.0f;
            Clock::time_point due {};
        };

        std::mutex gMutex;
        std::map<uint64_t, std::string> gTeams;
        std::map<uint64_t, Hit> gLastHit;
        std::map<uint64_t, Life> gLife; // tick thread only
        std::map<uint32_t, Zone> gZones;
        uint32_t gNextZone = 1;
        std::vector<PendingDamage> gPending;
        Clock::time_point gZonesAt {};
        // Props: script id -> entity id (0 until made on the tick thread), like World.spawnNpc.
        std::atomic<uint64_t> gNextProp {1};
        std::map<uint64_t, uint64_t> gPropEntity;
        // Props carried by a player (World.attachProp): script id -> carrier, under gMutex, used on the tick
        // thread. Put down where the carrier was last seen when they die, leave, or detachProp says so.
        struct Carried {
            uint64_t player = 0;
            glm::vec3 last {};       // the carrier's last position
            float heading = 0.0f;    // and heading
            glm::vec3 followed {};   // where the entity was last put (streaming)
            float lift = 0.0f;       // fallback height of the bone above the carrier's feet
            glm::vec3 offset {};
        };
        std::map<uint64_t, Carried> gCarried;

        // --- Script values ---

        void Throw(v8::Isolate *isolate, const std::string &message) {
            isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, message.c_str()).ToLocalChecked()));
        }

        v8::Local<v8::String> Str(v8::Isolate *isolate, const std::string &text) {
            return v8::String::NewFromUtf8(isolate, text.c_str(), v8::NewStringType::kNormal, static_cast<int>(text.size())).ToLocalChecked();
        }

        bool Number(v8::Isolate *isolate, v8::Local<v8::Value> value, double &out) {
            return value->IsNumber() && value->NumberValue(isolate->GetCurrentContext()).To(&out) && std::isfinite(out);
        }

        bool Position(v8::Isolate *isolate, v8::Local<v8::Value> value, float out[3]) {
            auto context = isolate->GetCurrentContext();
            for (int i = 0; i < 3; ++i) {
                v8::Local<v8::Value> v;
                const bool got = value->IsArray() ? value.As<v8::Array>()->Get(context, i).ToLocal(&v)
                               : value->IsObject() ? value.As<v8::Object>()->Get(context, Str(isolate, std::string(1, static_cast<char>('x' + i)))).ToLocal(&v)
                                                   : false;
                double d = 0.0;
                if (!got || !Number(isolate, v, d)) {
                    return false;
                }
                out[i] = static_cast<float>(d);
            }
            return true;
        }

        v8::Local<v8::Object> Vec(v8::Isolate *isolate, float x, float y, float z) {
            auto context = isolate->GetCurrentContext();
            auto out     = v8::Object::New(isolate);
            out->Set(context, Str(isolate, "x"), v8::Number::New(isolate, x)).Check();
            out->Set(context, Str(isolate, "y"), v8::Number::New(isolate, y)).Check();
            out->Set(context, Str(isolate, "z"), v8::Number::New(isolate, z)).Check();
            return out;
        }

        // A player argument: a Player object (its id) or an id.
        uint64_t IdOf(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double d = 0.0;
            if (value->IsObject()) {
                v8::Local<v8::Value> id;
                if (!value.As<v8::Object>()->Get(isolate->GetCurrentContext(), Str(isolate, "id")).ToLocal(&id)) {
                    return 0;
                }
                value = id;
            }
            return Number(isolate, value, d) && d > 0.0 ? static_cast<uint64_t>(d) : 0;
        }

        std::string Text(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            const v8::String::Utf8Value utf8(isolate, value);
            return *utf8 ? std::string(*utf8, utf8.length()) : std::string();
        }

        float Heading(const glm::quat &q) {
            return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
        }

        std::string Hex(const uint8_t *bytes, size_t size) {
            static constexpr char kDigits[] = "0123456789abcdef";
            std::string out;
            for (size_t i = 0; i < size; ++i) {
                out += kDigits[bytes[i] >> 4];
                out += kDigits[bytes[i] & 15];
            }
            return out;
        }

        // --- Players as the server has them ---

        struct PlayerState {
            uint64_t id = 0;
            MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
            glm::vec3 position {};
            float heading   = 0.0f;
            float health    = -1.0f;
            float maxHealth = 0.0f;
            std::string nickname;
            std::string weapon; // the type GUID in hex of the weapon they hold, empty when none
            std::string form;   // the NPC config they play instead of their Na'vi, empty for the Na'vi
        };

        PlayerState Fill(const Shared::Entities::PlayerEntity &player, uint64_t id) {
            PlayerState out;
            out.id        = id;
            out.owner     = player.ownerGUID;
            out.position  = player.position;
            out.heading   = Heading(player.rotation);
            out.health    = player.health;
            out.maxHealth = player.maxHealth;
            out.nickname  = player.nickname;
            if (player.weapon.present) {
                out.weapon = Hex(player.weapon.type, sizeof(player.weapon.type));
            }
            out.form.assign(player.form.config, strnlen(player.form.config, sizeof(player.form.config)));
            return out;
        }

        std::optional<PlayerState> ReadPlayer(uint64_t id) {
            auto *replication = gServer && id ? Replication(*gServer) : nullptr;
            if (!replication) {
                return std::nullopt;
            }
            const auto player = replication->GetWorld().Read<Shared::Entities::PlayerEntity>(id);
            if (!player) {
                return std::nullopt;
            }
            return Fill(*player, id);
        }

        std::vector<PlayerState> ReadPlayers() {
            std::vector<PlayerState> out;
            auto *replication = gServer ? Replication(*gServer) : nullptr;
            if (!replication) {
                return out;
            }
            replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
                out.push_back(Fill(*player, player.Id()));
            });
            return out;
        }

        bool Alive(const PlayerState &player) {
            return player.maxHealth > 0.0f ? player.health > 0.0f : player.health != 0.0f;
        }

        // A player with a game to tell (not the bot, not a replay).
        bool HasGame(const PlayerState &player) {
            return player.owner != MafiaNet::UNASSIGNED_PEER_GUID;
        }

        template <typename T>
        void SendTo(const PlayerState &player, T &payload) {
            auto *net = gServer->GetNetworkingEngine()->GetNetworkServer();
            if (net && HasGame(player)) {
                net->SendRPC(payload, MafiaNet::ToGuid(player.owner));
            }
        }

        // The server's own health of a player with a game (features/security/server_player.h), written.
        template <typename Fn>
        bool WithServerPlayer(uint64_t id, Fn &&fn) {
            auto *replication = gServer && id ? Replication(*gServer) : nullptr;
            if (!replication) {
                return false;
            }
            auto entity  = replication->GetWorld().Write<Shared::Entities::PlayerEntity>(id);
            auto *player = entity ? dynamic_cast<Security::ServerPlayer *>(&*entity) : nullptr;
            if (!player) {
                return false;
            }
            fn(*player);
            return true;
        }

        bool HealthEnforced() {
            return gServer && gServer->GetSecurity().HealthMode() == Security::CheckMode::Enforce;
        }

        // Damage a script decides: taken off the server's health first; what to tell their game.
        float ServerDamage(const PlayerState &player, float amount) {
            float told = amount;
            WithServerPlayer(player.id, [&](Security::ServerPlayer &entity) {
                told = entity.TakeDamage(amount);
            });
            return told;
        }

        void SendAction(const PlayerState &player, uint8_t kind, const float position[3], float heading) {
            auto &security = gServer->GetSecurity();
            if (kind == Shared::RPC::PlayerAction::Teleport || kind == Shared::RPC::PlayerAction::Revive) {
                security.GrantTeleport(player.id, 5.0);
            }
            if (kind != Shared::RPC::PlayerAction::Teleport) {
                security.GrantHeal(player.id, 5.0);
                if (HasGame(player)) {
                    WithServerPlayer(player.id, [](Security::ServerPlayer &entity) {
                        entity.HealByServer(-1.0f); // to their maximum, alive
                    });
                }
            }
            Shared::RPC::PlayerAction action;
            action.kind = kind;
            std::copy(position, position + 3, action.position);
            action.heading = heading;
            SendTo(player, action);
        }

        void SendDamage(const PlayerState &player, float amount, uint64_t attacker) {
            Shared::RPC::Damage damage;
            damage.targetId = player.id;
            damage.sourceId = attacker;
            damage.amount   = amount;
            SendTo(player, damage);
        }

        // --- Events to the scripts ---

        struct Arg {
            enum Kind : uint8_t { Player, Number, String, Null } kind = Null;
            uint64_t id = 0;
            double number = 0.0;
            std::string text;
        };
        Arg PlayerArg(uint64_t id) {
            return id ? Arg {Arg::Player, id} : Arg {};
        }
        Arg NumberArg(double n) {
            Arg a;
            a.kind   = Arg::Number;
            a.number = n;
            return a;
        }
        Arg StringArg(const std::string &text) {
            if (text.empty()) {
                return {};
            }
            Arg a;
            a.kind = Arg::String;
            a.text = text;
            return a;
        }

        void Emit(const char *eventName, std::vector<Arg> args) {
            gServer->PostToScripts([name = std::string(eventName), args = std::move(args)]() {
                auto *module  = gServer->GetScriptingModule();
                auto *engine  = module ? module->GetEngine() : nullptr;
                auto *manager = module ? module->GetResourceManager() : nullptr;
                if (!engine || !manager || !engine->IsInitialized()) {
                    return;
                }
                Framework::Scripting::EngineScope scope(engine);
                v8::Isolate *isolate = scope.Isolate();
                std::vector<v8::Local<v8::Value>> values;
                for (const auto &arg : args) {
                    switch (arg.kind) {
                    case Arg::Player: values.push_back(gServer->WrapScriptPlayer(isolate, arg.id)); break;
                    case Arg::Number: values.push_back(v8::Number::New(isolate, arg.number)); break;
                    case Arg::String: values.push_back(Str(isolate, arg.text)); break;
                    default: values.push_back(v8::Null(isolate)); break;
                    }
                }
                manager->GetEvents().EmitReserved(isolate, scope.Context(), name, values);
            });
        }

        // --- Players ---

        v8::Local<v8::Value> Wrap(v8::Isolate *isolate, uint64_t id) {
            return gServer->WrapScriptPlayer(isolate, id);
        }

        v8::Local<v8::Array> WrapAll(v8::Isolate *isolate, const std::vector<uint64_t> &ids) {
            auto context = isolate->GetCurrentContext();
            auto out     = v8::Array::New(isolate, static_cast<int>(ids.size()));
            for (uint32_t i = 0; i < ids.size(); ++i) {
                out->Set(context, i, Wrap(isolate, ids[i])).Check();
            }
            return out;
        }

        // The player of the first argument, or a TypeError naming the call.
        std::optional<PlayerState> Target(const v8::FunctionCallbackInfo<v8::Value> &args, const char *call) {
            v8::Isolate *isolate = args.GetIsolate();
            const uint64_t id    = args.Length() > 0 ? IdOf(isolate, args[0]) : 0;
            if (!id) {
                Throw(isolate, std::string(call) + ": expected a player (or its id)");
                return std::nullopt;
            }
            return ReadPlayer(id); // gone: nullopt, no error
        }

        void All(const v8::FunctionCallbackInfo<v8::Value> &args) {
            std::vector<uint64_t> ids;
            for (const auto &player : ReadPlayers()) {
                ids.push_back(player.id);
            }
            args.GetReturnValue().Set(WrapAll(args.GetIsolate(), ids));
        }

        void Get(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint64_t id = args.Length() > 0 ? IdOf(args.GetIsolate(), args[0]) : 0;
            if (id && ReadPlayer(id)) {
                args.GetReturnValue().Set(Wrap(args.GetIsolate(), id));
                return;
            }
            args.GetReturnValue().SetNull();
        }

        void ByAccount(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (args.Length() < 1 || !args[0]->IsString()) {
                return;
            }
            const std::string account = Text(args.GetIsolate(), args[0]);
            for (const auto &player : ReadPlayers()) {
                if (!account.empty() && gServer->GetSecurity().AccountOf(player.id) == account) {
                    args.GetReturnValue().Set(Wrap(args.GetIsolate(), player.id));
                    return;
                }
            }
        }

        // Players.byName(text): the first whose nickname starts with it, case ignored.
        void ByName(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (args.Length() < 1 || !args[0]->IsString()) {
                return;
            }
            const auto lower = [](std::string text) {
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                return text;
            };
            const std::string wanted = lower(Text(args.GetIsolate(), args[0]));
            for (const auto &player : ReadPlayers()) {
                if (!wanted.empty() && lower(player.nickname).rfind(wanted, 0) == 0) {
                    args.GetReturnValue().Set(Wrap(args.GetIsolate(), player.id));
                    return;
                }
            }
        }

        void GetName(const v8::FunctionCallbackInfo<v8::Value> &args) {
            if (const auto player = Target(args, "Players.getName")) {
                args.GetReturnValue().Set(Str(args.GetIsolate(), player->nickname));
            }
        }

        void GetPosition(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (const auto player = Target(args, "Players.getPosition")) {
                args.GetReturnValue().Set(Vec(args.GetIsolate(), player->position.x, player->position.y, player->position.z));
            }
        }

        void GetHeading(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (const auto player = Target(args, "Players.getHeading")) {
                args.GetReturnValue().Set(v8::Number::New(args.GetIsolate(), player->heading));
            }
        }

        // {health, max}: the server's health (health_check enforce, docs/design/health.md), else as the
        // player's game reports it (health negative until known).
        void GetHealth(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (const auto player = Target(args, "Players.getHealth")) {
                v8::Isolate *isolate = args.GetIsolate();
                auto context         = isolate->GetCurrentContext();
                auto out             = v8::Object::New(isolate);
                out->Set(context, Str(isolate, "health"), v8::Number::New(isolate, player->health)).Check();
                out->Set(context, Str(isolate, "max"), v8::Number::New(isolate, player->maxHealth)).Check();
                args.GetReturnValue().Set(out);
            }
        }

        void IsAlive(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const auto player = Target(args, "Players.isAlive");
            args.GetReturnValue().Set(player && Alive(*player));
        }

        // Players.teleport(player, [x, y, z], heading?) -> bool (false: gone or no game).
        void Teleport(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float at[3] {};
            double heading = 0.0;
            if (args.Length() < 2 || !Position(isolate, args[1], at) || (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading))) {
                Throw(isolate, "Players.teleport: expected (player, [x, y, z], heading?)");
                return;
            }
            const auto player = Target(args, "Players.teleport");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            const float h = args.Length() > 2 && !args[2]->IsUndefined() ? static_cast<float>(heading) : player->heading;
            SendAction(*player, Shared::RPC::PlayerAction::Teleport, at, h);
            args.GetReturnValue().Set(true);
        }

        void Heal(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const auto player = Target(args, "Players.heal");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            const float at[3] {player->position.x, player->position.y, player->position.z};
            SendAction(*player, Shared::RPC::PlayerAction::Heal, at, player->heading);
            args.GetReturnValue().Set(true);
        }

        // Players.revive(player, [x, y, z]?, heading?): back to life there (where they lie by default);
        // healed when alive.
        void Revive(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            const auto player    = Target(args, "Players.revive");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            float at[3] {player->position.x, player->position.y, player->position.z};
            double heading = player->heading;
            if (args.Length() > 1 && !args[1]->IsUndefined() && !Position(isolate, args[1], at)) {
                Throw(isolate, "Players.revive: expected (player, [x, y, z]?, heading?)");
                return;
            }
            if (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading)) {
                Throw(isolate, "Players.revive: heading must be a number (radians)");
                return;
            }
            SendAction(*player, Shared::RPC::PlayerAction::Revive, at, static_cast<float>(heading));
            args.GetReturnValue().Set(true);
        }

        // Players.respawn(player, [x, y, z], heading?): alive and healed there, dead or not.
        void Respawn(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float at[3] {};
            double heading = 0.0;
            if (args.Length() < 2 || !Position(isolate, args[1], at) || (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading))) {
                Throw(isolate, "Players.respawn: expected (player, [x, y, z], heading?)");
                return;
            }
            const auto player = Target(args, "Players.respawn");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            if (Alive(*player)) {
                SendAction(*player, Shared::RPC::PlayerAction::Teleport, at, static_cast<float>(heading));
                SendAction(*player, Shared::RPC::PlayerAction::Heal, at, static_cast<float>(heading));
            }
            else {
                SendAction(*player, Shared::RPC::PlayerAction::Revive, at, static_cast<float>(heading));
            }
            args.GetReturnValue().Set(true);
        }

        void Kill(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const auto player = Target(args, "Players.kill");
            if (!player || !HasGame(*player) || !Alive(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            if (const float told = ServerDamage(*player, kKillAmount); told > 0.0f) {
                SendDamage(*player, told, 0);
            }
            args.GetReturnValue().Set(true);
        }

        // Players.damage(player, amount, attacker?): off their health on their game; the attacker (a
        // player) is credited with a death it causes.
        void Damage(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            double amount        = 0.0;
            if (args.Length() < 2 || !Number(isolate, args[1], amount) || amount <= 0.0) {
                Throw(isolate, "Players.damage: expected (player, amount > 0, attacker?)");
                return;
            }
            const auto player = Target(args, "Players.damage");
            if (!player || !HasGame(*player) || !Alive(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            const uint64_t attacker = args.Length() > 2 ? IdOf(isolate, args[2]) : 0;
            if (attacker) {
                const auto from = ReadPlayer(attacker);
                std::lock_guard lock(gMutex);
                gLastHit[player->id] = {attacker, from ? from->weapon : std::string(), Clock::now()};
            }
            if (const float told = ServerDamage(*player, static_cast<float>(amount)); told > 0.0f) {
                SendDamage(*player, told, attacker);
            }
            args.GetReturnValue().Set(true);
        }

        // Players.setHealth(player, value): <= 0 kills; above the health now heals fully, then takes the
        // difference off (the game has no set; its own maximum caps it): health_check enforce, the
        // server's value is set at once and its correction takes the difference off once the heal
        // shows; otherwise half a second later.
        void SetHealth(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            double value         = 0.0;
            if (args.Length() < 2 || !Number(isolate, args[1], value)) {
                Throw(isolate, "Players.setHealth: expected (player, value)");
                return;
            }
            const auto player = Target(args, "Players.setHealth");
            if (!player || !HasGame(*player) || player->maxHealth <= 0.0f) {
                args.GetReturnValue().Set(false);
                return;
            }
            const float wanted = static_cast<float>(value);
            if (wanted <= 0.0f) {
                if (Alive(*player)) {
                    if (const float told = ServerDamage(*player, kKillAmount); told > 0.0f) {
                        SendDamage(*player, told, 0);
                    }
                }
            }
            else if (!Alive(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            else if (wanted < player->health) {
                if (const float told = ServerDamage(*player, player->health - wanted); told > 0.0f) {
                    SendDamage(*player, told, 0);
                }
            }
            else if (wanted > player->health) {
                const float at[3] {player->position.x, player->position.y, player->position.z};
                SendAction(*player, Shared::RPC::PlayerAction::Heal, at, player->heading);
                WithServerPlayer(player->id, [wanted](Security::ServerPlayer &entity) {
                    entity.HealByServer(wanted);
                });
                // enforce: the server's value is `wanted` now, and it brings their game down to it
                // once the heal shows (docs/design/health.md). Otherwise the difference half a second later.
                if (wanted < player->maxHealth && !HealthEnforced()) {
                    std::lock_guard lock(gMutex);
                    gPending.push_back({player->id, player->maxHealth - wanted, Clock::now() + std::chrono::milliseconds(500)});
                }
            }
            args.GetReturnValue().Set(true);
        }

        void SendCommand(const PlayerState &player, const std::string &op, const std::string &json) {
            Shared::RPC::ScriptCommand command;
            command.op   = op;
            command.args = json;
            SendTo(player, command);
        }

        std::string Stringify(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            v8::Local<v8::String> text;
            if (!v8::JSON::Stringify(isolate->GetCurrentContext(), value).ToLocal(&text)) {
                return {};
            }
            return Text(isolate, text);
        }

        // Players.giveItems(player, [[name, count], ...]): put in their inventory by their game (item
        // instance names: the game's armory and catalog, docs/re/item_ids.md).
        void GiveItems(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 2 || !args[1]->IsArray()) {
                Throw(isolate, "Players.giveItems: expected (player, [[name, count], ...])");
                return;
            }
            const auto player = Target(args, "Players.giveItems");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            const std::string json = Stringify(isolate, args[1]);
            if (json.empty() || json.size() > Shared::RPC::ScriptCommand::kMaxArgs) {
                Throw(isolate, "Players.giveItems: too many items");
                return;
            }
            SendCommand(*player, "give", json);
            args.GetReturnValue().Set(true);
        }

        // Players.giveWeapon(player, name) and Players.giveAmmo(player, name, count).
        void GiveOne(const v8::FunctionCallbackInfo<v8::Value> &args, const char *call, bool ammo) {
            v8::Isolate *isolate = args.GetIsolate();
            double count         = 1.0;
            if (args.Length() < 2 || !args[1]->IsString() || (ammo && (args.Length() < 3 || !Number(isolate, args[2], count) || count < 1.0))) {
                Throw(isolate, std::string(call) + (ammo ? ": expected (player, ammo item name, count >= 1)" : ": expected (player, weapon item name)"));
                return;
            }
            const auto player = Target(args, call);
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            auto list = v8::Array::New(isolate, 1);
            auto item = v8::Array::New(isolate, 2);
            auto context = isolate->GetCurrentContext();
            item->Set(context, 0, args[1]).Check();
            item->Set(context, 1, v8::Number::New(isolate, std::min(count, 100000.0))).Check();
            list->Set(context, 0, item).Check();
            SendCommand(*player, "give", Stringify(isolate, list));
            args.GetReturnValue().Set(true);
        }
        void GiveWeapon(const v8::FunctionCallbackInfo<v8::Value> &args) {
            GiveOne(args, "Players.giveWeapon", false);
        }
        void GiveAmmo(const v8::FunctionCallbackInfo<v8::Value> &args) {
            GiveOne(args, "Players.giveAmmo", true);
        }

        // Players.setForm(player, name | null, {flying, scale}?) (docs/design/forms.md): the player's game plays
        // that NPC config (or a short name: "amp", "hexapede", "banshee", "samson"...) instead of the Na'vi;
        // null: the Na'vi. The game checks the name against its config database; what it plays comes back
        // replicated (Players.getForm), and every other game shows it.
        void SetForm(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 2 || !(args[1]->IsNullOrUndefined() || args[1]->IsString())) {
                Throw(isolate, "Players.setForm: expected (player, name | null, {flying, scale}?)");
                return;
            }
            const std::string name = args[1]->IsString() ? Text(isolate, args[1]) : std::string();
            if (name.size() > 63 || !std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '\''; })) {
                Throw(isolate, "Players.setForm: a config name is up to 63 characters of [A-Za-z0-9_']");
                return;
            }
            const auto player = Target(args, "Players.setForm");
            if (!player || !HasGame(*player)) {
                args.GetReturnValue().Set(false);
                return;
            }
            auto context = isolate->GetCurrentContext();
            auto list    = v8::Array::New(isolate, 2);
            list->Set(context, 0, name.empty() ? v8::Null(isolate).As<v8::Value>() : args[1]).Check();
            list->Set(context, 1, args.Length() > 2 && args[2]->IsObject() ? args[2] : v8::Object::New(isolate).As<v8::Value>()).Check();
            SendCommand(*player, "form", Stringify(isolate, list));
            args.GetReturnValue().Set(true);
        }

        // Players.getForm(player) -> the NPC config they play (as their game reports it), or null for the Na'vi.
        void GetForm(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().SetNull();
            if (const auto player = Target(args, "Players.getForm"); player && !player->form.empty()) {
                args.GetReturnValue().Set(Str(args.GetIsolate(), player->form));
            }
        }

        // Players.setTeam(player, team | null): kept by the server for this connection.
        void SetTeam(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            const uint64_t id    = args.Length() > 0 ? IdOf(isolate, args[0]) : 0;
            if (!id || args.Length() < 2) {
                Throw(isolate, "Players.setTeam: expected (player, team | null)");
                return;
            }
            const std::string team = args[1]->IsNullOrUndefined() ? std::string() : Text(isolate, args[1]);
            std::lock_guard lock(gMutex);
            if (team.empty()) {
                gTeams.erase(id);
            }
            else {
                gTeams[id] = team.substr(0, 64);
            }
        }

        void GetTeam(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint64_t id = args.Length() > 0 ? IdOf(args.GetIsolate(), args[0]) : 0;
            const std::string team = TeamOf(id);
            if (team.empty()) {
                args.GetReturnValue().SetNull();
            }
            else {
                args.GetReturnValue().Set(Str(args.GetIsolate(), team));
            }
        }

        void InTeam(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const std::string team = args.Length() > 0 && !args[0]->IsNullOrUndefined() ? Text(args.GetIsolate(), args[0]) : std::string();
            std::vector<uint64_t> ids;
            for (const auto &player : ReadPlayers()) {
                if (TeamOf(player.id) == team) {
                    ids.push_back(player.id);
                }
            }
            args.GetReturnValue().Set(WrapAll(args.GetIsolate(), ids));
        }

        // --- World: props, time, weather, population ---

        void SpawnProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float at[3] {};
            double heading = 0.0, scale = 1.0;
            if (args.Length() < 2 || !args[0]->IsString() || !Position(isolate, args[1], at) || (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading))) {
                Throw(isolate, "World.spawnProp: expected (name, [x, y, z], heading?, {scale}?)");
                return;
            }
            if (args.Length() > 3 && args[3]->IsObject()) {
                v8::Local<v8::Value> v;
                if (args[3].As<v8::Object>()->Get(isolate->GetCurrentContext(), Str(isolate, "scale")).ToLocal(&v) && !v->IsUndefined() && (!Number(isolate, v, scale) || scale <= 0.0 || scale > 100.0)) {
                    Throw(isolate, "World.spawnProp: scale must be a number in (0, 100]");
                    return;
                }
            }
            const std::string name = Text(isolate, args[0]);
            if (name.empty() || name.size() > 200 || !gServer || !gWorld) {
                Throw(isolate, "World.spawnProp: bad prop name, or the world is not ready");
                return;
            }
            const uint64_t prop = gNextProp.fetch_add(1);
            {
                std::lock_guard lock(gMutex);
                gPropEntity[prop] = 0;
            }
            gServer->PostToTick([prop, name, h = static_cast<float>(heading), s = static_cast<float>(scale), x = at[0], y = at[1], z = at[2]] {
                const float position[3] {x, y, z};
                std::lock_guard lock(gMutex);
                const auto it = gPropEntity.find(prop);
                if (it == gPropEntity.end()) {
                    return; // removed before it was made
                }
                it->second = gWorld->SpawnScriptedProp(name, position, h, s);
                if (!it->second) {
                    gPropEntity.erase(it);
                }
            });
            args.GetReturnValue().Set(v8::Number::New(isolate, static_cast<double>(prop)));
        }

        uint64_t PropOf(v8::Isolate *isolate, const v8::FunctionCallbackInfo<v8::Value> &args) {
            double d = 0.0;
            if (args.Length() < 1 || !Number(isolate, args[0], d) || d < 1.0) {
                return 0;
            }
            const uint64_t prop = static_cast<uint64_t>(d);
            std::lock_guard lock(gMutex);
            return gPropEntity.count(prop) ? prop : 0;
        }

        void RemoveProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint64_t prop = PropOf(args.GetIsolate(), args);
            if (!prop || !gServer) {
                args.GetReturnValue().Set(false);
                return;
            }
            gServer->PostToTick([prop] {
                std::lock_guard lock(gMutex);
                const auto it = gPropEntity.find(prop);
                if (it == gPropEntity.end()) {
                    return;
                }
                if (it->second) {
                    gWorld->RemoveScriptedProp(it->second);
                }
                gPropEntity.erase(it);
                gCarried.erase(prop);
            });
            args.GetReturnValue().Set(true);
        }

        // World.moveProp(prop, [x, y, z], heading?): placed anew there (each client spawns it again).
        void MoveProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float at[3] {};
            double heading = 0.0;
            if (args.Length() < 2 || !Position(isolate, args[1], at) || (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading))) {
                Throw(isolate, "World.moveProp: expected (prop, [x, y, z], heading?)");
                return;
            }
            const uint64_t prop = PropOf(isolate, args);
            if (!prop || !gServer) {
                args.GetReturnValue().Set(false);
                return;
            }
            gServer->PostToTick([prop, h = static_cast<float>(heading), x = at[0], y = at[1], z = at[2]] {
                const float position[3] {x, y, z};
                std::lock_guard lock(gMutex);
                const auto it = gPropEntity.find(prop);
                if (it != gPropEntity.end() && it->second) {
                    gWorld->MoveScriptedProp(it->second, position, h);
                }
            });
            args.GetReturnValue().Set(true);
        }

        // World.getProp(prop) -> {name, position, heading, scale, attachedTo} or null (unknown or not made yet).
        void GetProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            args.GetReturnValue().SetNull();
            const uint64_t prop = PropOf(isolate, args);
            uint64_t entity     = 0;
            {
                std::lock_guard lock(gMutex);
                const auto it = gPropEntity.find(prop);
                entity        = it != gPropEntity.end() ? it->second : 0;
            }
            auto *replication = entity && gServer ? Replication(*gServer) : nullptr;
            if (!replication) {
                return;
            }
            std::string name;
            glm::vec3 position {};
            float heading = 0.0f, scale = 1.0f;
            uint64_t carrier = 0;
            {
                std::lock_guard lock(gMutex);
                const auto carried = gCarried.find(prop);
                carrier            = carried != gCarried.end() ? carried->second.player : 0;
            }
            {
                const auto entityRef = replication->GetWorld().Read<Shared::Entities::WorldPropEntity>(entity);
                if (!entityRef) {
                    return;
                }
                name     = entityRef->name;
                position = entityRef->position;
                heading  = entityRef->heading;
                scale    = entityRef->scale;
            }
            auto context = isolate->GetCurrentContext();
            auto out     = v8::Object::New(isolate);
            out->Set(context, Str(isolate, "name"), Str(isolate, name)).Check();
            out->Set(context, Str(isolate, "position"), Vec(isolate, position.x, position.y, position.z)).Check();
            out->Set(context, Str(isolate, "heading"), v8::Number::New(isolate, heading)).Check();
            out->Set(context, Str(isolate, "scale"), v8::Number::New(isolate, scale)).Check();
            out->Set(context, Str(isolate, "attachedTo"), carrier ? Wrap(isolate, carrier) : v8::Null(isolate).As<v8::Value>()).Check();
            args.GetReturnValue().Set(out);
        }

        // A quaternion [x, y, z, w] or {x, y, z, w}, normalised.
        bool Quaternion(v8::Isolate *isolate, v8::Local<v8::Value> value, float out[4]) {
            auto context = isolate->GetCurrentContext();
            static constexpr const char *kNames[4] {"x", "y", "z", "w"};
            float length = 0.0f;
            for (int i = 0; i < 4; ++i) {
                v8::Local<v8::Value> v;
                const bool got = value->IsArray() ? value.As<v8::Array>()->Get(context, i).ToLocal(&v)
                               : value->IsObject() ? value.As<v8::Object>()->Get(context, Str(isolate, kNames[i])).ToLocal(&v)
                                                   : false;
                double d = 0.0;
                if (!got || !Number(isolate, v, d)) {
                    return false;
                }
                out[i] = static_cast<float>(d);
                length += out[i] * out[i];
            }
            length = std::sqrt(length);
            if (length < 1e-4f) {
                return false;
            }
            for (int i = 0; i < 4; ++i) {
                out[i] /= length;
            }
            return true;
        }

        // Tick thread, under gMutex: the carried prop put down there (its entity a new revision, not carried).
        void PutDown(uint64_t prop, const glm::vec3 &at, float heading) {
            const auto entity = gPropEntity.find(prop);
            if (entity != gPropEntity.end() && entity->second) {
                const float position[3] {at.x, at.y, at.z};
                gWorld->DetachScriptedProp(entity->second, position, heading);
            }
            gCarried.erase(prop);
        }

        // World.attachProp(prop, player, bone?, offset?): the prop carried by that player, each game placing
        // its copy on the player's character at that bone (a skeleton bone name such as "C_spine_04"; the
        // character's root when empty or not in its skeleton). offset: [x, y, z] or {position: [x, y, z],
        // rotation: [x, y, z, w]}, in the bone's axes. Put down where the player is when they die or leave.
        void AttachProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            Shared::Entities::PropAttachment attach;
            const char *usage = "World.attachProp: expected (prop, player, bone?, [x, y, z] | {position, rotation}?)";
            if (args.Length() < 2) {
                Throw(isolate, usage);
                return;
            }
            if (args.Length() > 2 && !args[2]->IsNullOrUndefined()) {
                if (!args[2]->IsString()) {
                    Throw(isolate, usage);
                    return;
                }
                const std::string bone = Text(isolate, args[2]);
                if (bone.size() > Shared::Entities::PropAttachment::kMaxBone) {
                    Throw(isolate, "World.attachProp: bone name too long");
                    return;
                }
                std::memcpy(attach.bone, bone.data(), bone.size());
            }
            if (args.Length() > 3 && !args[3]->IsNullOrUndefined()) {
                const auto offset = args[3];
                bool ok           = true;
                if (offset->IsArray()) {
                    ok = Position(isolate, offset, attach.offset);
                }
                else if (offset->IsObject()) {
                    auto context = isolate->GetCurrentContext();
                    v8::Local<v8::Value> position, rotation;
                    if (offset.As<v8::Object>()->Get(context, Str(isolate, "position")).ToLocal(&position) && !position->IsUndefined()) {
                        ok = Position(isolate, position, attach.offset);
                    }
                    if (ok && offset.As<v8::Object>()->Get(context, Str(isolate, "rotation")).ToLocal(&rotation) && !rotation->IsUndefined()) {
                        ok = Quaternion(isolate, rotation, attach.rotation);
                    }
                }
                else {
                    ok = false;
                }
                if (!ok || std::fabs(attach.offset[0]) > 10.0f || std::fabs(attach.offset[1]) > 10.0f || std::fabs(attach.offset[2]) > 10.0f) {
                    Throw(isolate, "World.attachProp: offset must be [x, y, z] (within 10 m) or {position: [x, y, z], rotation: [x, y, z, w]}");
                    return;
                }
            }
            const uint64_t prop   = PropOf(isolate, args);
            const uint64_t player = IdOf(isolate, args[1]);
            const auto carrier    = ReadPlayer(player);
            if (!prop || !carrier || !gServer || !gWorld) {
                args.GetReturnValue().Set(false);
                return;
            }
            attach.target = player;
            gServer->PostToTick([prop, attach] {
                const auto carrier = ReadPlayer(attach.target);
                std::lock_guard lock(gMutex);
                const auto entity = gPropEntity.find(prop);
                if (!carrier || entity == gPropEntity.end() || !entity->second || !gWorld->AttachScriptedProp(entity->second, attach)) {
                    return; // the carrier left, or the prop is gone or was refused
                }
                Carried &carried = gCarried[prop];
                carried.player   = attach.target;
                carried.last     = carrier->position;
                carried.heading  = carrier->heading;
                carried.followed = glm::vec3(1.0e9f);
                carried.lift     = attach.bone[0] ? 1.2f : 0.0f;
                carried.offset   = glm::vec3(attach.offset[0], attach.offset[1], attach.offset[2]);
            });
            args.GetReturnValue().Set(true);
        }

        // World.detachProp(prop, [x, y, z]?, heading?): put down there, else where its carrier is.
        void DetachProp(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float at[3] {};
            double heading = 0.0;
            const bool placed = args.Length() > 1 && !args[1]->IsNullOrUndefined();
            if ((placed && !Position(isolate, args[1], at)) || (args.Length() > 2 && !args[2]->IsNullOrUndefined() && !Number(isolate, args[2], heading))) {
                Throw(isolate, "World.detachProp: expected (prop, [x, y, z]?, heading?)");
                return;
            }
            const bool turned   = args.Length() > 2 && !args[2]->IsNullOrUndefined();
            const uint64_t prop = PropOf(isolate, args);
            if (!prop || !gServer || !gWorld) {
                args.GetReturnValue().Set(false);
                return;
            }
            {
                std::lock_guard lock(gMutex);
                if (!gCarried.count(prop)) {
                    args.GetReturnValue().Set(false);
                    return;
                }
            }
            gServer->PostToTick([prop, placed, turned, h = static_cast<float>(heading), x = at[0], y = at[1], z = at[2]] {
                std::lock_guard lock(gMutex);
                const auto carried = gCarried.find(prop);
                if (carried == gCarried.end()) {
                    return;
                }
                PutDown(prop, placed ? glm::vec3(x, y, z) : carried->second.last, turned ? h : carried->second.heading);
            });
            args.GetReturnValue().Set(true);
        }

        // World.setTime(hour | null), World.setWeather(state), World.setPopulation(args): the admin
        // commands /time, /weather, /population (features/rules), run as the console.
        void ConsoleCommand(const v8::FunctionCallbackInfo<v8::Value> &args, const char *command, const char *usage) {
            v8::Isolate *isolate = args.GetIsolate();
            std::vector<std::string> words;
            if (args.Length() > 0 && args[0]->IsNullOrUndefined()) {
                words.push_back("off");
            }
            else if (args.Length() > 0 && (args[0]->IsString() || args[0]->IsNumber())) {
                std::string text = Text(isolate, args[0]);
                size_t from      = 0;
                while (from < text.size()) {
                    const size_t space = text.find(' ', from);
                    const std::string word = text.substr(from, space == std::string::npos ? std::string::npos : space - from);
                    if (!word.empty()) {
                        words.push_back(word);
                    }
                    from = space == std::string::npos ? text.size() : space + 1;
                }
            }
            if (words.empty() || words.size() > 4) {
                Throw(isolate, usage);
                return;
            }
            gServer->OnConsoleCommand("", command, words);
        }
        void SetTime(const v8::FunctionCallbackInfo<v8::Value> &args) {
            ConsoleCommand(args, "time", "World.setTime: expected (hour 0..24 | null)");
        }
        void SetWeather(const v8::FunctionCallbackInfo<v8::Value> &args) {
            ConsoleCommand(args, "weather", "World.setWeather: expected (\"good\" | \"overcast\" | \"clearing\" | \"rain\" | \"storm\" | \"free\")");
        }
        void SetPopulation(const v8::FunctionCallbackInfo<v8::Value> &args) {
            ConsoleCommand(args, "population", "World.setPopulation: expected (\"all\" | \"none\" | \"config\" | \"<kind> on|off\")");
        }

        // --- Zones ---

        bool Inside(const Zone &zone, const glm::vec3 &p) {
            if (zone.sphere) {
                const float dx = p.x - zone.a[0], dy = p.y - zone.a[1], dz = p.z - zone.a[2];
                return dx * dx + dy * dy + dz * dz <= zone.b[0] * zone.b[0];
            }
            return p.x >= zone.a[0] && p.x <= zone.b[0] && p.y >= zone.a[1] && p.y <= zone.b[1] && p.z >= zone.a[2] && p.z <= zone.b[2];
        }

        void AddZone(const v8::FunctionCallbackInfo<v8::Value> &args, Zone zone) {
            std::lock_guard lock(gMutex);
            if (gZones.size() >= 4096) {
                Throw(args.GetIsolate(), "Zones: too many zones");
                return;
            }
            const uint32_t id = gNextZone++;
            gZones[id]        = std::move(zone);
            args.GetReturnValue().Set(v8::Number::New(args.GetIsolate(), id));
        }

        // Zones.sphere([x, y, z], radius) -> zone
        void Sphere(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            Zone zone;
            double radius = 0.0;
            if (args.Length() < 2 || !Position(isolate, args[0], zone.a) || !Number(isolate, args[1], radius) || radius <= 0.0) {
                Throw(isolate, "Zones.sphere: expected ([x, y, z], radius > 0)");
                return;
            }
            zone.sphere = true;
            zone.b[0]   = static_cast<float>(radius);
            AddZone(args, std::move(zone));
        }

        // Zones.box([x, y, z], [x, y, z]) -> zone: two opposite corners, axis-aligned.
        void Box(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            Zone zone;
            float a[3] {}, b[3] {};
            if (args.Length() < 2 || !Position(isolate, args[0], a) || !Position(isolate, args[1], b)) {
                Throw(isolate, "Zones.box: expected ([x, y, z], [x, y, z]) (opposite corners)");
                return;
            }
            zone.sphere = false;
            for (int i = 0; i < 3; ++i) {
                zone.a[i] = std::min(a[i], b[i]);
                zone.b[i] = std::max(a[i], b[i]);
            }
            AddZone(args, std::move(zone));
        }

        uint32_t ZoneOf(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double d = 0.0;
            return Number(isolate, value, d) && d >= 1.0 && d < 4294967296.0 ? static_cast<uint32_t>(d) : 0;
        }

        void RemoveZone(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint32_t id = args.Length() > 0 ? ZoneOf(args.GetIsolate(), args[0]) : 0;
            std::lock_guard lock(gMutex);
            args.GetReturnValue().Set(gZones.erase(id) > 0);
        }

        // Zones.contains(zone, [x, y, z] | player) -> bool
        void Contains(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            const uint32_t id    = args.Length() > 0 ? ZoneOf(isolate, args[0]) : 0;
            float p[3] {};
            if (args.Length() < 2) {
                Throw(isolate, "Zones.contains: expected (zone, [x, y, z] | player)");
                return;
            }
            if (!Position(isolate, args[1], p)) {
                const auto player = ReadPlayer(IdOf(isolate, args[1]));
                if (!player) {
                    args.GetReturnValue().Set(false);
                    return;
                }
                p[0] = player->position.x;
                p[1] = player->position.y;
                p[2] = player->position.z;
            }
            std::lock_guard lock(gMutex);
            const auto it = gZones.find(id);
            args.GetReturnValue().Set(it != gZones.end() && Inside(it->second, glm::vec3(p[0], p[1], p[2])));
        }

        // Zones.players(zone) -> the players inside at the last check (5 a second).
        void ZonePlayers(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const uint32_t id = args.Length() > 0 ? ZoneOf(args.GetIsolate(), args[0]) : 0;
            std::vector<uint64_t> ids;
            {
                std::lock_guard lock(gMutex);
                const auto it = gZones.find(id);
                if (it != gZones.end()) {
                    ids.assign(it->second.inside.begin(), it->second.inside.end());
                }
            }
            args.GetReturnValue().Set(WrapAll(args.GetIsolate(), ids));
        }

        // --- UI: the client's UI calls run on players' games ---

        void UiCall(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            const std::string op = Text(isolate, args.Data());
            if (args.Length() < 1) {
                Throw(isolate, "UI: expected (target, ...): a player, an id, an array of them, or null for everyone");
                return;
            }
            auto context = isolate->GetCurrentContext();
            auto rest    = v8::Array::New(isolate, std::max(0, args.Length() - 1));
            for (int i = 1; i < args.Length(); ++i) {
                rest->Set(context, static_cast<uint32_t>(i - 1), args[i]).Check();
            }
            const std::string json = Stringify(isolate, rest);
            if (json.empty() || json.size() > Shared::RPC::ScriptCommand::kMaxArgs) {
                Throw(isolate, "UI: arguments not JSON, or too large");
                return;
            }
            std::vector<uint64_t> ids;
            if (args[0]->IsNullOrUndefined()) {
                for (const auto &player : ReadPlayers()) {
                    ids.push_back(player.id);
                }
            }
            else if (args[0]->IsArray()) {
                auto list = args[0].As<v8::Array>();
                for (uint32_t i = 0; i < list->Length(); ++i) {
                    v8::Local<v8::Value> v;
                    if (list->Get(context, i).ToLocal(&v)) {
                        ids.push_back(IdOf(isolate, v));
                    }
                }
            }
            else {
                ids.push_back(IdOf(isolate, args[0]));
            }
            int sent = 0;
            for (const uint64_t id : ids) {
                if (const auto player = ReadPlayer(id); player && HasGame(*player)) {
                    SendCommand(*player, op, json);
                    ++sent;
                }
            }
            args.GetReturnValue().Set(sent);
        }

        void Set(v8::Isolate *isolate, v8::Local<v8::Object> object, const char *name, v8::FunctionCallback callback, const char *data = nullptr) {
            auto context = isolate->GetCurrentContext();
            v8::Local<v8::Value> value;
            if (data) {
                value = Str(isolate, data);
            }
            object->Set(context, Str(isolate, name), v8::FunctionTemplate::New(isolate, callback, value)->GetFunction(context).ToLocalChecked()).Check();
        }

        v8::Local<v8::Object> Global(v8::Isolate *isolate, v8::Local<v8::Object> global, const char *name) {
            auto context = isolate->GetCurrentContext();
            v8::Local<v8::Value> existing;
            if (global->Get(context, Str(isolate, name)).ToLocal(&existing) && existing->IsObject()) {
                return existing.As<v8::Object>();
            }
            auto object = v8::Object::New(isolate);
            global->Set(context, Str(isolate, name), object).Check();
            return object;
        }
    } // namespace

    void Attach(Server &server, World::WorldModule &world) {
        gServer = &server;
        gWorld  = &world;
    }

    void Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        auto players = Global(isolate, global, "Players");
        Set(isolate, players, "all", All);
        Set(isolate, players, "get", Get);
        Set(isolate, players, "byAccount", ByAccount);
        Set(isolate, players, "byName", ByName);
        Set(isolate, players, "getName", GetName);
        Set(isolate, players, "getPosition", GetPosition);
        Set(isolate, players, "getHeading", GetHeading);
        Set(isolate, players, "getHealth", GetHealth);
        Set(isolate, players, "isAlive", IsAlive);
        Set(isolate, players, "teleport", Teleport);
        Set(isolate, players, "heal", Heal);
        Set(isolate, players, "revive", Revive);
        Set(isolate, players, "respawn", Respawn);
        Set(isolate, players, "kill", Kill);
        Set(isolate, players, "damage", Damage);
        Set(isolate, players, "setHealth", SetHealth);
        Set(isolate, players, "giveWeapon", GiveWeapon);
        Set(isolate, players, "giveAmmo", GiveAmmo);
        Set(isolate, players, "giveItems", GiveItems);
        Set(isolate, players, "setTeam", SetTeam);
        Set(isolate, players, "getTeam", GetTeam);
        Set(isolate, players, "inTeam", InTeam);
        Set(isolate, players, "setForm", SetForm);
        Set(isolate, players, "getForm", GetForm);

        auto world = Global(isolate, global, "World");
        Set(isolate, world, "spawnProp", SpawnProp);
        Set(isolate, world, "removeProp", RemoveProp);
        Set(isolate, world, "moveProp", MoveProp);
        Set(isolate, world, "getProp", GetProp);
        Set(isolate, world, "attachProp", AttachProp);
        Set(isolate, world, "detachProp", DetachProp);
        Set(isolate, world, "setTime", SetTime);
        Set(isolate, world, "setWeather", SetWeather);
        Set(isolate, world, "setPopulation", SetPopulation);

        auto zones = Global(isolate, global, "Zones");
        Set(isolate, zones, "sphere", Sphere);
        Set(isolate, zones, "box", Box);
        Set(isolate, zones, "remove", RemoveZone);
        Set(isolate, zones, "contains", Contains);
        Set(isolate, zones, "players", ZonePlayers);

        auto ui = Global(isolate, global, "UI");
        Set(isolate, ui, "notify", UiCall, "ui.notify");
        Set(isolate, ui, "centerMessage", UiCall, "ui.center");
        Set(isolate, ui, "showText", UiCall, "ui.text");
        Set(isolate, ui, "hideText", UiCall, "ui.hideText");
        Set(isolate, ui, "timer", UiCall, "ui.timer");
        Set(isolate, ui, "marker", UiCall, "ui.marker");
        Set(isolate, ui, "removeMarker", UiCall, "ui.removeMarker");
        Set(isolate, ui, "scoreboard", UiCall, "ui.scoreboard");
        Set(isolate, ui, "showScoreboard", UiCall, "ui.showScoreboard");
        Set(isolate, ui, "clear", UiCall, "ui.clear");
    }

    void Update() {
        if (!gServer) {
            return;
        }
        const auto now = Clock::now();
        // The second half of setHealth.
        {
            std::vector<PendingDamage> due;
            {
                std::lock_guard lock(gMutex);
                for (auto it = gPending.begin(); it != gPending.end();) {
                    if (it->due <= now) {
                        due.push_back(*it);
                        it = gPending.erase(it);
                    }
                    else {
                        ++it;
                    }
                }
            }
            for (const auto &pending : due) {
                if (const auto player = ReadPlayer(pending.player); player && Alive(*player)) {
                    WithServerPlayer(player->id, [](Security::ServerPlayer &entity) {
                        entity.ExpectDamage();
                    });
                    SendDamage(*player, pending.amount, 0);
                }
            }
        }
        const auto players = ReadPlayers();
        // Deaths and spawns, from the health each player's game reports; deaths told after the carried
        // props are put down (a script reading World.getProp in playerDeath finds where it fell).
        std::vector<std::vector<Arg>> deaths;
        std::set<uint64_t> died;
        for (const auto &player : players) {
            if (player.maxHealth <= 0.0f || player.health < 0.0f) {
                continue; // not known yet
            }
            const Life now_ = player.health > 0.0f ? Life::Alive : Life::Dead;
            Life &was       = gLife[player.id];
            if (was == now_) {
                continue;
            }
            const Life before = was;
            was               = now_;
            if (now_ == Life::Alive) {
                Emit("playerSpawn", {PlayerArg(player.id)});
                continue;
            }
            if (before == Life::Unknown) {
                continue; // dead when first seen: no death of ours to tell
            }
            Hit hit;
            {
                std::lock_guard lock(gMutex);
                const auto it = gLastHit.find(player.id);
                if (it != gLastHit.end() && std::chrono::duration<double>(Clock::now() - it->second.at).count() <= kKillCredit) {
                    hit = it->second;
                }
                gLastHit.erase(player.id);
            }
            died.insert(player.id);
            deaths.push_back({PlayerArg(player.id), PlayerArg(hit.attacker), StringArg(hit.weapon)});
        }
        // Carried props: put down where a carrier died, else their entity kept on the carrier (streaming;
        // each game places its copy on the carrier's bone itself).
        {
            std::lock_guard lock(gMutex);
            std::vector<uint64_t> drop;
            for (auto &[prop, carried] : gCarried) {
                const auto player = std::find_if(players.begin(), players.end(), [&](const PlayerState &p) {
                    return p.id == carried.player;
                });
                if (player == players.end()) {
                    continue; // left: OnPlayerDisconnect puts it down
                }
                carried.last    = player->position;
                carried.heading = player->heading;
                if (died.count(player->id)) {
                    drop.push_back(prop);
                    continue;
                }
                const float c = std::cos(carried.heading), s = std::sin(carried.heading);
                const glm::vec3 at = carried.last + glm::vec3(carried.offset.x * c + carried.offset.z * s, carried.lift + carried.offset.y, -carried.offset.x * s + carried.offset.z * c);
                const auto entity  = gPropEntity.find(prop);
                if (glm::length(at - carried.followed) > 0.25f && entity != gPropEntity.end() && entity->second) {
                    const float position[3] {at.x, at.y, at.z};
                    gWorld->FollowScriptedProp(entity->second, position);
                    carried.followed = at;
                }
            }
            for (const uint64_t prop : drop) {
                const Carried carried = gCarried[prop];
                PutDown(prop, carried.last, carried.heading);
            }
        }
        for (auto &args : deaths) {
            Emit("playerDeath", std::move(args));
        }
        // Zones, 5 times a second.
        if (now - gZonesAt < std::chrono::milliseconds(200)) {
            return;
        }
        gZonesAt = now;
        std::vector<std::pair<uint32_t, uint64_t>> entered, left;
        {
            std::lock_guard lock(gMutex);
            for (auto &[id, zone] : gZones) {
                std::set<uint64_t> inside;
                for (const auto &player : players) {
                    if (Inside(zone, player.position)) {
                        inside.insert(player.id);
                    }
                }
                for (const uint64_t p : inside) {
                    if (!zone.inside.count(p)) {
                        entered.emplace_back(id, p);
                    }
                }
                for (const uint64_t p : zone.inside) {
                    if (!inside.count(p)) {
                        left.emplace_back(id, p);
                    }
                }
                zone.inside = std::move(inside);
            }
        }
        for (const auto &[zone, player] : left) {
            Emit("zoneLeave", {NumberArg(zone), PlayerArg(player)});
        }
        for (const auto &[zone, player] : entered) {
            Emit("zoneEnter", {NumberArg(zone), PlayerArg(player)});
        }
    }

    void OnPlayerDisconnect(uint64_t playerId) {
        if (gServer) {
            // The props they carried, put down where they were last seen (on the tick thread, as every
            // change of the world).
            gServer->PostToTick([playerId] {
                std::lock_guard lock(gMutex);
                std::vector<uint64_t> drop;
                for (const auto &[prop, carried] : gCarried) {
                    if (carried.player == playerId) {
                        drop.push_back(prop);
                    }
                }
                for (const uint64_t prop : drop) {
                    const Carried carried = gCarried[prop];
                    PutDown(prop, carried.last, carried.heading);
                }
            });
        }
        std::lock_guard lock(gMutex);
        gTeams.erase(playerId);
        gLastHit.erase(playerId);
        for (auto &[id, zone] : gZones) {
            zone.inside.erase(playerId); // no zoneLeave: playerDisconnect says it
        }
        // gLife is the tick thread's: a gone player's entry stays, harmless (ids are not reused soon).
    }

    void NotifyDamage(uint64_t attacker, uint64_t victim, float amount) {
        if (!gServer) {
            return;
        }
        const auto from    = ReadPlayer(attacker);
        const std::string weapon = from ? from->weapon : std::string();
        {
            std::lock_guard lock(gMutex);
            gLastHit[victim] = {attacker, weapon, Clock::now()};
        }
        Emit("playerDamage", {PlayerArg(victim), PlayerArg(attacker), NumberArg(amount), StringArg(weapon)});
    }

    std::string TeamOf(uint64_t playerId) {
        std::lock_guard lock(gMutex);
        const auto it = gTeams.find(playerId);
        return it != gTeams.end() ? it->second : std::string();
    }
} // namespace AvatarMP::Features::ScriptApi
