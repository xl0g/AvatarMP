#include "server.h"

#include "features/world/world_module.h"
#include "features/api/api_module.h"
#include "features/bot/bot_module.h"
#include "features/combat/combat_module.h"
#include "features/commands/commands_module.h"
#include "features/player/player_module.h"
#include "features/recording/recording_service.h"
#include "features/rules/rules_module.h"

#include <logging/logger.h>

namespace AvatarMP {
    // The modules are complete types only here.
    Server::Server()  = default;
    Server::~Server() = default;

    void Server::PostInit() {
        // The modules are built here, before the packet thread starts (the Framework starts it after
        // PostInit), each from the ones it uses. Say goes through the commands module, built last:
        // nothing says anything before PostInit returns.
        const auto say = [this](const std::string &text) {
            _commands->Say(text);
        };
        _recordingService = std::make_unique<Features::Recording::RecordingService>(*this, say);
        _bot              = std::make_unique<Features::Bot::BotModule>(*this, say);
        _rules            = std::make_unique<Features::Rules::RulesModule>(*this, *_bot, say);
        _world            = std::make_unique<Features::World::WorldModule>(*this);
        _player           = std::make_unique<Features::Player::PlayerModule>(*this, *_bot, *_recordingService);
        _combat           = std::make_unique<Features::Combat::CombatModule>(*this, *_bot, *_recordingService);
        _api              = std::make_unique<Features::Api::ApiModule>(*this, *_player);
        _commands         = std::make_unique<Features::Commands::CommandsModule>(*this, *_api, *_bot, *_rules, *_recordingService, *_world);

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
        RunTickTasks();
        _commands->RunTestCommands();
        _bot->Update();
        _recordingService->Update();
        _player->LogPositions();
        _player->UpdateInfo();
        _rules->Update();
        _world->Update();
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text, EntityWorld &world) {
        _commands->OnChatMessage(senderNetworkId, text, world);
    }

    void Server::OnChatCommand(uint64_t senderNetworkId, const std::string &, const std::string &command, const std::vector<std::string> &args, EntityWorld &) {
        _commands->OnChatCommand(senderNetworkId, command, args);
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, EntityWorld &world) {
        _player->OnPlayerConnect(info, world);
        _world->OnPlayerConnect(info.guid);
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid, EntityWorld &world) {
        _player->OnPlayerDisconnect(guid, world);
    }
} // namespace AvatarMP
