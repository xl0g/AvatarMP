#include "server.h"

#include <chrono>
#include <cstdlib>

#include "features/world/world_module.h"
#include "core/script_world.h"
#include "features/api/api_module.h"
#include "features/bot/bot_module.h"
#include "features/combat/combat_module.h"
#include "features/commands/commands_module.h"
#include "features/player/player_module.h"
#include "features/player/presentation_relay.h"
#include "features/recording/recording_service.h"
#include "features/script_api/script_api.h"
#include "features/rules/rules_module.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"
#include "features/voice/voice_module.h"
#include "shared/features/player/player_entity.h"

#include <logging/logger.h>
#include <integrations/server/scripting/module.h>
#include <scripting/engine_scope.h>
#include <scripting/node_engine.h>

namespace AvatarMP {
    // The modules are complete types only here.
    Server::Server() = default;
    Server::~Server() {
        Features::Security::ServerPlayer::security.store(nullptr, std::memory_order_release);
        Features::Security::ServerPlayer::recording.store(nullptr, std::memory_order_release);
    }

    void Server::PostInit() {
        // The modules are built here, before the packet thread starts (the Framework starts it after
        // PostInit), each from the ones it uses. Say goes through the commands module, built last:
        // nothing says anything before PostInit returns.
        const auto say = [this](const std::string &text) {
            _commands->Say(text);
        };
        _security = std::make_unique<Features::Security::SecurityModule>(*this);
        _relay    = std::make_unique<Features::Player::PresentationRelay>(*this);
        Features::Security::ServerPlayer::security.store(_security.get(), std::memory_order_release);
        _recordingService = std::make_unique<Features::Recording::RecordingService>(*this, say);
        Features::Security::ServerPlayer::recording.store(_recordingService.get(), std::memory_order_release);
        _bot              = std::make_unique<Features::Bot::BotModule>(*this, say);
        _rules            = std::make_unique<Features::Rules::RulesModule>(*this, *_bot, say);
        _world            = std::make_unique<Features::World::WorldModule>(*this);
        _player           = std::make_unique<Features::Player::PlayerModule>(*this, *_bot, *_recordingService);
        _combat           = std::make_unique<Features::Combat::CombatModule>(*this, *_bot, *_recordingService);
        _api              = std::make_unique<Features::Api::ApiModule>(*this, *_player);
        _commands         = std::make_unique<Features::Commands::CommandsModule>(*this, *_api, *_bot, *_rules, *_recordingService, *_world);
        _voice            = std::make_unique<Features::Voice::VoiceModule>(*this);

        ScriptWorld::Attach(*this, *_world);
        Features::ScriptApi::Attach(*this, *_world);
        _player->ConfigureStreaming();
        _api->RegisterEndpoints();
        _player->RegisterRpcs();
        _combat->RegisterRpcs();

        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        if (_recordingService) {
            _recordingService->Reset();
        }
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    void Server::PostToTick(std::function<void()> task) {
        std::lock_guard lock(_tickTasksMutex);
        _tickTasks.push_back(std::move(task));
    }

    void Server::RunTickTasks() {
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard lock(_tickTasksMutex);
            tasks.swap(_tickTasks);
        }
        for (auto &task : tasks) {
            task();
        }
    }

    void Server::PostUpdate() {
        _security->Update();
        RunTickTasks();
        _commands->RunTestCommands();
        _bot->Update();
        _recordingService->Update();
        _player->ApplyLooks();
        _player->LogPositions();
        _player->UpdateInfo();
        _rules->Update();
        _world->Update();
        Features::ScriptApi::Update();
        _voice->Update();
        WatchResourceFiles();
    }

    // Development mode (opts.developmentMode): the resource manager reloads a resource whose files
    // changed, and sends it to the clients again, but only polls when the integration asks it to.
    void Server::WatchResourceFiles() {
        if (!std::getenv("AVATARMP_DEV_RESOURCES")) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - _lastFileWatch < std::chrono::seconds(1)) {
            return;
        }
        _lastFileWatch = now;
        PostToScripts([this]() {
            auto *module = GetScriptingModule();
            if (!module || !module->GetResourceManager()) {
                return;
            }
            if (!_fileWatchOn) {
                module->SetDevMode(true); // opts.developmentMode alone left the manager's devMode off
                _fileWatchOn = true;
                Framework::Logging::GetLogger("AvatarMP")->info("resources: reloaded when their files change (AVATARMP_DEV_RESOURCES)");
            }
            module->GetResourceManager()->ProcessFileWatch();
        });
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text, EntityWorld &world) {
        _commands->OnChatMessage(senderNetworkId, text, world);
    }

    void Server::OnChatCommand(uint64_t senderNetworkId, const std::string &, const std::string &command, const std::vector<std::string> &args, EntityWorld &) {
        _commands->OnChatCommand(senderNetworkId, command, args);
    }

    void Server::OnConsoleCommand(const std::string &, const std::string &command, const std::vector<std::string> &args) {
        _commands->OnConsoleCommand(command, args);
    }

    void Server::OnPlayerVoiceStateChanged(uint64_t networkId, bool talking) {
        if (_voice) {
            _voice->OnTalking(networkId, talking);
        }
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, EntityWorld &world) {
        _player->OnPlayerConnect(info, world);
        _world->OnPlayerConnect(info.guid);
    }

    void Server::EmitPlayerEvent(const char *eventName, uint64_t playerId) {
        PostToScripts([this, name = std::string(eventName), playerId]() {
            auto *module = GetScriptingModule();
            auto *engine = module ? module->GetEngine() : nullptr;
            auto *manager = module ? module->GetResourceManager() : nullptr;
            if (!engine || !manager || !engine->IsInitialized()) {
                return;
            }
            Framework::Scripting::EngineScope scope(engine);
            std::vector<v8::Local<v8::Value>> args {WrapScriptPlayer(scope.Isolate(), playerId)};
            manager->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), name, args);
        });
    }

    void Server::EmitScriptEvent(const char *eventName, double value) {
        PostToScripts([this, name = std::string(eventName), value]() {
            auto *module  = GetScriptingModule();
            auto *engine  = module ? module->GetEngine() : nullptr;
            auto *manager = module ? module->GetResourceManager() : nullptr;
            if (!engine || !manager || !engine->IsInitialized()) {
                return;
            }
            Framework::Scripting::EngineScope scope(engine);
            std::vector<v8::Local<v8::Value>> args {v8::Number::New(scope.Isolate(), value)};
            manager->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), name, args);
        });
    }

    void Server::ModuleRegister(Framework::Scripting::Engine *engine) {
        auto *nodeEngine = dynamic_cast<Framework::Scripting::NodeEngine *>(engine);
        if (!nodeEngine) {
            return;
        }
        v8::Isolate *isolate = nodeEngine->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = nodeEngine->GetContext();
        v8::Context::Scope contextScope(context);
        ScriptWorld::Register(isolate, context->Global());
        Features::ScriptApi::Register(isolate, context->Global());
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid, EntityWorld &world) {
        uint64_t avatar = 0;
        world.ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player->ownerGUID == guid) {
                avatar = player.Id();
            }
        });
        if (avatar) {
            EmitPlayerEvent("playerDisconnect", avatar);
            Features::ScriptApi::OnPlayerDisconnect(avatar);
        }
        _player->OnPlayerDisconnect(guid, world);
        _security->OnPlayerDisconnect(guid);
    }
} // namespace AvatarMP
