#include "application.h"

#include <logging/logger.h>

namespace AvatarMP::Core {
    std::unique_ptr<Application> gApplication;
    std::string gProjectPath;

    void Application::PostInit() {
        Framework::Logging::GetLogger("AvatarMP")->info("Client initialized");
    }

    void Application::PostUpdate() {}

    void Application::PreShutdown() {}

    void Application::OnConnectionFinalized(float serverTickRate) {
        Framework::Logging::GetLogger("AvatarMP")->info("Connected (tick rate {})", serverTickRate);
    }

    void Application::OnConnectionClosed() {
        Framework::Logging::GetLogger("AvatarMP")->info("Disconnected");
    }
} // namespace AvatarMP::Core
