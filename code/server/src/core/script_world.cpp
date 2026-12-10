#include "script_world.h"

#include "server.h"

#include "features/security/security_module.h"
#include "features/world/world_module.h"
#include "core/module_support.h"
#include "shared/features/world/world_npc_entity.h"

#include <logging/logger.h>

#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <string>

namespace AvatarMP::ScriptWorld {
    namespace {
        Server *gServer                      = nullptr;
        Features::World::WorldModule *gWorld = nullptr;
        std::atomic<uint64_t> gNextNpc {1};
        std::mutex gMutex;
        std::map<uint64_t, uint64_t> gEntityOf; // script npc -> entity id (0 until made)
        std::map<uint64_t, uint64_t> gNpcOf;    // entity id -> script npc

        void Throw(v8::Isolate *isolate, const char *message) {
            isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, message).ToLocalChecked()));
        }

        bool Number(v8::Isolate *isolate, v8::Local<v8::Value> value, float &out) {
            double d = 0.0;
            if (!value->IsNumber() || !value->NumberValue(isolate->GetCurrentContext()).To(&d) || !std::isfinite(d)) {
                return false;
            }
            out = static_cast<float>(d);
            return true;
        }

        bool Position(v8::Isolate *isolate, v8::Local<v8::Value> value, float out[3]) {
            auto context = isolate->GetCurrentContext();
            if (value->IsArray()) {
                auto array = value.As<v8::Array>();
                if (array->Length() < 3) {
                    return false;
                }
                for (uint32_t i = 0; i < 3; ++i) {
                    v8::Local<v8::Value> v;
                    if (!array->Get(context, i).ToLocal(&v) || !Number(isolate, v, out[i])) {
                        return false;
                    }
                }
                return true;
            }
            if (value->IsObject()) {
                auto object = value.As<v8::Object>();
                const char *keys[] {"x", "y", "z"};
                for (int i = 0; i < 3; ++i) {
                    v8::Local<v8::Value> v;
                    if (!object->Get(context, v8::String::NewFromUtf8(isolate, keys[i]).ToLocalChecked()).ToLocal(&v) || !Number(isolate, v, out[i])) {
                        return false;
                    }
                }
                return true;
            }
            return false;
        }

        void SpawnNpc(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float position[3] {};
            if (args.Length() < 2 || !args[0]->IsString() || !Position(isolate, args[1], position)) {
                Throw(isolate, "World.spawnNpc: expected (config, [x, y, z], heading?, {respawn}?)");
                return;
            }
            if (!gServer || !gWorld) {
                Throw(isolate, "World.spawnNpc: the world is not ready");
                return;
            }
            const v8::String::Utf8Value config(isolate, args[0]);
            const std::string name = *config ? *config : "";
            if (name.empty() || name.size() > 128) {
                Throw(isolate, "World.spawnNpc: bad config name");
                return;
            }
            float heading = 0.0f;
            if (args.Length() > 2 && !args[2]->IsUndefined() && !Number(isolate, args[2], heading)) {
                Throw(isolate, "World.spawnNpc: heading must be a number (radians)");
                return;
            }
            bool respawn = false;
            if (args.Length() > 3 && args[3]->IsObject()) {
                v8::Local<v8::Value> v;
                if (args[3].As<v8::Object>()->Get(isolate->GetCurrentContext(), v8::String::NewFromUtf8Literal(isolate, "respawn")).ToLocal(&v)) {
                    respawn = v->BooleanValue(isolate);
                }
            }
            const uint64_t npc = gNextNpc.fetch_add(1);
            {
                std::lock_guard lock(gMutex);
                gEntityOf[npc] = 0;
            }
            gServer->PostToTick([npc, name, heading, respawn, p0 = position[0], p1 = position[1], p2 = position[2]] {
                const float at[3] {p0, p1, p2};
                std::lock_guard lock(gMutex);
                const auto it = gEntityOf.find(npc);
                if (it == gEntityOf.end()) {
                    return; // removed before it was made
                }
                const uint64_t entity = gWorld->SpawnScripted(name, at, heading, respawn);
                if (!entity) {
                    Framework::Logging::GetLogger("AvatarMP")->warn("World.spawnNpc({}): not made (the world is not up)", name);
                    gEntityOf.erase(it);
                    return;
                }
                it->second     = entity;
                gNpcOf[entity] = npc;
            });
            args.GetReturnValue().Set(v8::Number::New(isolate, static_cast<double>(npc)));
        }

        void RemoveNpc(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            float n = 0.0f;
            if (args.Length() < 1 || !Number(isolate, args[0], n) || !gServer) {
                args.GetReturnValue().Set(false);
                return;
            }
            const uint64_t npc = static_cast<uint64_t>(args[0].As<v8::Number>()->Value());
            {
                std::lock_guard lock(gMutex);
                if (!gEntityOf.count(npc)) {
                    args.GetReturnValue().Set(false);
                    return;
                }
            }
            gServer->PostToTick([npc] {
                std::lock_guard lock(gMutex);
                const auto it = gEntityOf.find(npc);
                if (it == gEntityOf.end()) {
                    return;
                }
                if (it->second) {
                    gWorld->RemoveScripted(it->second);
                    gNpcOf.erase(it->second);
                }
                gEntityOf.erase(it);
            });
            args.GetReturnValue().Set(true);
        }

        // World.getNpc(npc) -> {position: {x, y, z}, heading, health} (health: negative until known, 0 dead),
        // or null (unknown, or not made yet).
        void GetNpc(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            args.GetReturnValue().SetNull();
            float n = 0.0f;
            if (args.Length() < 1 || !Number(isolate, args[0], n) || !gServer) {
                return;
            }
            uint64_t entity = 0;
            {
                std::lock_guard lock(gMutex);
                const auto it = gEntityOf.find(static_cast<uint64_t>(args[0].As<v8::Number>()->Value()));
                if (it == gEntityOf.end() || !it->second) {
                    return;
                }
                entity = it->second;
            }
            auto *replication = Replication(*gServer);
            if (!replication) {
                return;
            }
            float position[3] {}, heading = 0.0f, health = -1.0f;
            {
                const auto npc = replication->GetWorld().Read<Shared::Entities::WorldNpcEntity>(entity);
                if (!npc) {
                    return;
                }
                position[0] = npc->position.x;
                position[1] = npc->position.y;
                position[2] = npc->position.z;
                const glm::quat &q = npc->rotation;
                heading            = std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                health             = npc->health;
            }
            auto context = isolate->GetCurrentContext();
            auto out     = v8::Object::New(isolate);
            auto at      = v8::Object::New(isolate);
            at->Set(context, v8::String::NewFromUtf8Literal(isolate, "x"), v8::Number::New(isolate, position[0])).Check();
            at->Set(context, v8::String::NewFromUtf8Literal(isolate, "y"), v8::Number::New(isolate, position[1])).Check();
            at->Set(context, v8::String::NewFromUtf8Literal(isolate, "z"), v8::Number::New(isolate, position[2])).Check();
            out->Set(context, v8::String::NewFromUtf8Literal(isolate, "position"), at).Check();
            out->Set(context, v8::String::NewFromUtf8Literal(isolate, "heading"), v8::Number::New(isolate, heading)).Check();
            out->Set(context, v8::String::NewFromUtf8Literal(isolate, "health"), v8::Number::New(isolate, health)).Check();
            args.GetReturnValue().Set(out);
        }

        // Security.isAdmin(accountId) -> bool: listed in server.json "admins" (pass player.accountId, the
        // proven one).
        void IsAdmin(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsString() || !gServer) {
                args.GetReturnValue().Set(false);
                return;
            }
            const v8::String::Utf8Value account(isolate, args[0]);
            args.GetReturnValue().Set(*account && account.length() > 0 && gServer->GetSecurity().IsAdminAccount(*account));
        }
    } // namespace

    void Attach(Server &server, Features::World::WorldModule &world) {
        gServer = &server;
        gWorld  = &world;
        world.onNpcDied = [](uint64_t entity) {
            uint64_t npc = 0;
            {
                std::lock_guard lock(gMutex);
                const auto it = gNpcOf.find(entity);
                if (it == gNpcOf.end()) {
                    return; // not a script's
                }
                npc = it->second;
            }
            gServer->EmitScriptEvent("npcDied", static_cast<double>(npc));
        };
    }

    void Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        auto context = isolate->GetCurrentContext();
        auto world   = v8::Object::New(isolate);
        world->Set(context, v8::String::NewFromUtf8Literal(isolate, "spawnNpc"), v8::FunctionTemplate::New(isolate, SpawnNpc)->GetFunction(context).ToLocalChecked()).Check();
        world->Set(context, v8::String::NewFromUtf8Literal(isolate, "removeNpc"), v8::FunctionTemplate::New(isolate, RemoveNpc)->GetFunction(context).ToLocalChecked()).Check();
        world->Set(context, v8::String::NewFromUtf8Literal(isolate, "getNpc"), v8::FunctionTemplate::New(isolate, GetNpc)->GetFunction(context).ToLocalChecked()).Check();
        global->Set(context, v8::String::NewFromUtf8Literal(isolate, "World"), world).Check();
        auto security = v8::Object::New(isolate);
        security->Set(context, v8::String::NewFromUtf8Literal(isolate, "isAdmin"), v8::FunctionTemplate::New(isolate, IsAdmin)->GetFunction(context).ToLocalChecked()).Check();
        global->Set(context, v8::String::NewFromUtf8Literal(isolate, "Security"), security).Check();
    }
} // namespace AvatarMP::ScriptWorld
