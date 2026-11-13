#pragma once

#include <utils/safe_win32.h>

#include <integrations/client/instance.h>

#include <memory>
#include <string>

namespace AvatarMP::Core {
    class Application final: public Framework::Integrations::Client::Instance {
      public:
        void PostInit() override;
        void PostUpdate() override;
        void PreShutdown() override;

        void OnConnectionFinalized(float serverTickRate) override;
        void OnConnectionClosed() override;
    };

    extern std::unique_ptr<Application> gApplication;
    extern std::string gProjectPath;
} // namespace AvatarMP::Core
