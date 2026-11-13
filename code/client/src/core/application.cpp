#include "application.h"

#include "shared/version.h"

#include <external/imgui/widgets/corner_text.h>
#include <logging/logger.h>

#include <fmt/format.h>

namespace AvatarMP::Core {
    std::unique_ptr<Application> gApplication;
    std::string gProjectPath;

    void Application::PostInit() {
        Framework::Logging::GetLogger("AvatarMP")->info("Client initialized");
    }

    void Application::PostUpdate() {
        GetImGUI()->PushWidget([]() {
            Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_RIGHT_BOTTOM, fmt::format("AvatarMP {}", AvatarMP::Version::rel));
        });
    }

    void Application::PreShutdown() {}

    void Application::OnConnectionFinalized(float serverTickRate) {
        Framework::Logging::GetLogger("AvatarMP")->info("Connected (tick rate {})", serverTickRate);
    }

    void Application::OnConnectionClosed() {
        Framework::Logging::GetLogger("AvatarMP")->info("Disconnected");
    }
} // namespace AvatarMP::Core
