#include "voice_service.h"

#include "core/trace.h"
#include "game/camera.h"
#include "game/local_player.h"
#include "game/player_clone.h"

#include <utils/safe_win32.h>

#include <core_modules.h>
#include <external/imgui/widgets/nametag.h>
#include <voice/client/voice_client.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

namespace AvatarMP::Core {
    extern std::string gProjectPath;
}

namespace AvatarMP::Features::Voice {
    namespace {
        using Framework::Voice::TransmitMode;
        using Framework::Voice::VoiceClient;
        using Framework::Voice::VoiceTier;

        VoiceClient *Client() {
            return Framework::CoreModules::GetVoiceClient();
        }

        std::string SettingsPath() {
            return Core::gProjectPath + "\\voice.json";
        }

        std::string KeyName(int vk) {
            switch (vk) {
            case VK_MBUTTON: return "Middle mouse";
            case VK_XBUTTON1: return "Mouse 4";
            case VK_XBUTTON2: return "Mouse 5";
            default: break;
            }
            LONG scan = static_cast<LONG>(MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC)) << 16;
            // The extended keys (arrows, Insert, Home...) are named apart from the keypad's.
            if ((vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE || vk == VK_RCONTROL || vk == VK_RMENU) {
                scan |= 1 << 24;
            }
            char name[64] {};
            if (scan && GetKeyNameTextA(scan, name, sizeof(name)) > 0) {
                return name;
            }
            char code[16];
            std::snprintf(code, sizeof(code), "key 0x%02X", vk);
            return code;
        }

        void Hint(const char *text) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        }
    } // namespace

    void VoiceService::Load() {
        std::ifstream in(SettingsPath());
        if (in) {
            const auto saved = nlohmann::json::parse(in, nullptr, false);
            if (saved.is_object()) {
                _enabled          = saved.value("enabled", _enabled);
                _voiceActivity    = saved.value("mode", std::string("push_to_talk")) == "voice_activity";
                _key              = std::clamp(saved.value("key", _key), 0x04, 0xFE);
                _volume           = std::clamp(saved.value("volume", _volume), 0.0f, 4.0f);
                _threshold        = std::clamp(saved.value("threshold", _threshold), 0.001f, 0.5f);
                _releaseMs        = std::clamp(saved.value("release_ms", _releaseMs), 0, 2000);
                _noiseSuppression = saved.value("noise_suppression", _noiseSuppression);
                _tier             = std::clamp(saved.value("tier", _tier), 0, 2);
                _device           = saved.value("device", std::string());
            }
        }
        Core::Trace("voice: settings %s (%s, key %s, volume %.2f, device '%s')", in ? "loaded" : "defaults", _voiceActivity ? "voice activity" : "push-to-talk", KeyName(_key).c_str(), _volume, _device.c_str());
        Apply();
    }

    void VoiceService::Save() {
        nlohmann::json out {
            {"enabled", _enabled}, {"mode", _voiceActivity ? "voice_activity" : "push_to_talk"}, {"key", _key}, {"volume", _volume}, {"threshold", _threshold},
            {"release_ms", _releaseMs}, {"noise_suppression", _noiseSuppression}, {"tier", _tier}, {"device", _device},
        };
        std::ofstream file(SettingsPath(), std::ios::trunc);
        if (file) {
            file << out.dump(2);
        }
        _dirty = false;
    }

    // The settings the server's rules leave us, onto the voice client.
    void VoiceService::Apply() {
        auto *client = Client();
        if (!client) {
            return;
        }
        const bool enabled = _enabled && _serverAllows;
        if (!_applied || enabled != _appliedEnabled) {
            client->SetEnabled(enabled);
            _appliedEnabled = enabled;
            Core::Trace("voice: %s%s", enabled ? "on" : "off", !_serverAllows ? " (the server has no voice)" : "");
        }
        const bool activity = _serverMode == "voice_activity" || (_serverMode != "push_to_talk" && _voiceActivity);
        if (!_applied || static_cast<int>(activity) != _appliedMode) {
            client->SetTransmitMode(activity ? TransmitMode::VoiceActivity : TransmitMode::PushToTalk);
            _appliedMode = activity ? 1 : 0;
            Core::Trace("voice: %s", activity ? "voice activity" : "push-to-talk");
        }
        client->SetPushToTalkKey(_key);
        client->SetMasterVolume(_volume);
        client->SetVoiceActivationThreshold(_threshold);
        client->SetPushToTalkReleaseDelay(static_cast<uint32_t>(_releaseMs));
        if (client->IsNoiseSuppressionEnabled() != _noiseSuppression) {
            client->SetNoiseSuppression(_noiseSuppression);
        }
        if (client->GetTier() != static_cast<VoiceTier>(_tier)) {
            client->SetTier(static_cast<VoiceTier>(_tier));
        }
        if (client->GetCaptureDevice() != _device) {
            client->SetCaptureDevice(_device);
        }
        _applied = true;
    }

    void VoiceService::Update(const nlohmann::json &serverConfig, bool online, bool focused, bool typing) {
        auto *client = Client();
        if (!client) {
            return;
        }
        // The server's rules (server.json "mod", replicated): voice on/off and the modes allowed.
        bool allows      = true;
        std::string mode = "any";
        float range      = 0.0f;
        if (online && serverConfig.is_object()) {
            if (const auto it = serverConfig.find("voice"); it != serverConfig.end() && it->is_boolean()) {
                allows = it->get<bool>();
            }
            if (const auto it = serverConfig.find("voice_mode"); it != serverConfig.end() && it->is_string()) {
                mode = it->get<std::string>();
            }
            if (const auto it = serverConfig.find("voice_range"); it != serverConfig.end() && it->is_number()) {
                range = it->get<float>();
            }
        }
        if (allows != _serverAllows || mode != _serverMode || !_applied) {
            _serverAllows = allows;
            _serverMode   = mode;
            Core::Trace("voice: server rules: voice %s, mode %s", allows ? "on" : "off", mode.c_str());
            Apply();
        }
        _serverRange = range;

        // Our own tier, as the server holds it (it may set one itself).
        if (static_cast<int>(client->GetTier()) != _tier && client->GetTier() != VoiceTier::Count) {
            _tier  = static_cast<int>(client->GetTier());
            _dirty = true;
        }

        PollCapture();
        // Push-to-talk: the key's raw state; the Framework adds the release delay and ignores it
        // while the chat line is open (IsTextInputActive). Our own text fields and key capture block it too.
        const bool held = focused && !_capturing && (GetAsyncKeyState(_key) & 0x8000) != 0;
        client->SetPushToTalk(held);
        client->SetPushToTalkBlocked(typing || _capturing);
        // No character in the world (menus, loading): nothing goes out.
        client->SetTransmitBlocked(!Game::IsLocalInWorld());
        PublishListener();

        if (_dirty && GetTickCount64() - _savedAt >= 1000) {
            _savedAt = GetTickCount64();
            Save();
        }
    }

    // The listener: the game's camera (pan) and our character (distance; a third-person camera
    // stands metres behind it). The view matrix is world-to-view, row vectors (docs/re/camera.md):
    // as glm's column-major matrix it is the column-vector form, and its inverse's columns are the
    // camera's right, up, forward (D3D view space: +x right, +y up, +z forward) and position.
    void VoiceService::PublishListener() {
        float view[16], projection[16];
        if (!Game::CameraMatrices(view, projection)) {
            if (!_listenerWarned) {
                _listenerWarned = true;
                Core::Trace("voice: no camera yet, the listener is not published");
            }
            return;
        }
        const glm::mat4 cameraToWorld = glm::inverse(glm::make_mat4(view));
        Framework::Voice::ListenerTransform listener;
        listener.position = glm::vec3(cameraToWorld[3]);
        listener.right    = glm::normalize(glm::vec3(cameraToWorld[0]));
        listener.up       = glm::normalize(glm::vec3(cameraToWorld[1]));
        listener.forward  = glm::normalize(glm::vec3(cameraToWorld[2]));
        Game::LocalPlayerState local;
        if (Game::ReadLocalPlayer(local)) {
            listener.attenuationPosition = glm::vec3(local.position[0], local.position[1], local.position[2]);
        }
        if (!std::isfinite(listener.position.x) || !std::isfinite(listener.forward.x) || !std::isfinite(listener.right.x)) {
            return;
        }
        Client()->SetListenerTransform(listener);
    }

    // Waiting for the push-to-talk key: the first key or mouse button (not the left or right ones)
    // to go down. Escape cancels.
    void VoiceService::PollCapture() {
        if (!_capturing) {
            return;
        }
        for (int vk = 0x04; vk < 0xFF; ++vk) {
            const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
            const bool was  = _captureHeld[vk];
            _captureHeld[vk] = down;
            if (!down || was) {
                continue;
            }
            if (vk == VK_ESCAPE) {
                _capturing = false;
                return;
            }
            // Generic modifiers repeat the left/right ones, and F8 is the menu's.
            if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_F8) {
                continue;
            }
            _key       = vk;
            _capturing = false;
            _dirty     = true;
            Apply();
            Core::Trace("voice: push-to-talk key %s", KeyName(vk).c_str());
            return;
        }
    }

    void VoiceService::DrawSettings() {
        auto *client = Client();
        if (!client) {
            Hint("Voice is unavailable in this build (the Framework's voice client did not start).");
            return;
        }
        bool changed = false;
        ImGui::SeparatorText("Voice chat");
        if (!_serverAllows) {
            Hint("This server has no voice chat.");
        }
        changed |= ImGui::Checkbox("Voice chat on", &_enabled);
        Hint("Off: you neither talk nor hear anyone.");

        ImGui::SeparatorText("Microphone");
        const bool forced = _serverMode == "push_to_talk" || _serverMode == "voice_activity";
        ImGui::BeginDisabled(forced);
        int mode = forced ? (_serverMode == "voice_activity" ? 1 : 0) : (_voiceActivity ? 1 : 0);
        bool picked = ImGui::RadioButton("Push-to-talk", &mode, 0);
        ImGui::SameLine();
        picked |= ImGui::RadioButton("Voice activity (open mic)", &mode, 1);
        if (picked) {
            _voiceActivity = mode == 1;
            changed        = true;
        }
        ImGui::EndDisabled();
        if (forced) {
            Hint(_serverMode == "push_to_talk" ? "This server allows push-to-talk only." : "This server uses voice activity only.");
        }
        const std::string keyLabel = _capturing ? std::string("Press a key or mouse button... (Esc: cancel)") : "Push-to-talk key: " + KeyName(_key) + "  (change)";
        if (ImGui::Button(keyLabel.c_str(), ImVec2(-FLT_MIN, 0.0f)) && !_capturing) {
            _capturing = true;
            for (int vk = 0; vk < 256; ++vk) {
                _captureHeld[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
            }
        }
        changed |= ImGui::SliderInt("Release delay (ms)", &_releaseMs, 0, 1000);

        // Listed when the list is opened (each listing enumerates the system's devices).
        const std::string shown = _device.empty() ? std::string("System default") : _device;
        if (ImGui::BeginCombo("Input device", shown.c_str())) {
            if (!_deviceListOpen) {
                _deviceListOpen = true;
                _devices        = client->ListCaptureDevices();
            }
            if (ImGui::Selectable("System default", _device.empty())) {
                _device = {};
                changed = true;
            }
            for (const auto &name : _devices) {
                if (ImGui::Selectable(name.c_str(), name == _device)) {
                    _device = name;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        else {
            _deviceListOpen = false;
        }

        // Mic test: the level before the gate, against the voice activity threshold.
        const float level = client->GetInputLevel();
        {
            ImGui::TextUnformatted("Mic level");
            ImGui::SameLine();
            const ImVec2 at   = ImGui::GetCursorScreenPos();
            const float width = std::max(ImGui::GetContentRegionAvail().x, 50.0f);
            const float h     = ImGui::GetTextLineHeight();
            auto *draw        = ImGui::GetWindowDrawList();
            // Full scale is loud; voices sit around 0.02..0.2: shown on a square-root scale.
            const auto toX = [&](float v) {
                return at.x + width * std::sqrt(std::clamp(v, 0.0f, 1.0f));
            };
            draw->AddRectFilled(at, ImVec2(at.x + width, at.y + h), IM_COL32(40, 40, 40, 255), 3.0f);
            const bool open = client->IsTransmitting();
            draw->AddRectFilled(at, ImVec2(toX(level), at.y + h), open ? IM_COL32(80, 200, 110, 255) : IM_COL32(150, 150, 150, 255), 3.0f);
            const float tx = toX(_threshold);
            draw->AddLine(ImVec2(tx, at.y - 2.0f), ImVec2(tx, at.y + h + 2.0f), IM_COL32(240, 190, 60, 255), 2.0f);
            ImGui::Dummy(ImVec2(width, h));
        }
        changed |= ImGui::SliderFloat("Voice activity threshold", &_threshold, 0.001f, 0.3f, "%.3f", ImGuiSliderFlags_Logarithmic);
        Hint(client->HasMicrophone() ? "Speak: the bar is green while your voice goes out. The yellow line is the voice activity threshold."
                                     : "No microphone open (offline, voice off, or none found: you can still hear others).");
        changed |= ImGui::Checkbox("Noise suppression", &_noiseSuppression);

        ImGui::SeparatorText("Hearing");
        changed |= ImGui::SliderFloat("Voice volume", &_volume, 0.0f, 2.0f, "%.2f");
        static const char *const kTiers[] = {"Whisper", "Normal", "Shout"};
        if (ImGui::Combo("Your voice carries", &_tier, kTiers, 3)) {
            changed = true;
        }
        if (_serverRange > 0.0f) {
            ImGui::TextDisabled("A normal voice carries %.0f m on this server.", _serverRange);
        }
        ImGui::TextDisabled("%s", client->IsLocalTalking() ? "You are talking." : (client->IsEnabled() ? "Voice session ready when online." : "Voice off."));
        if (changed) {
            _dirty = true;
            Apply();
        }
    }

    void VoiceService::DrawLocalIndicator() {
        auto *client = Client();
        if (!client || !client->IsEnabled()) {
            return;
        }
        const float alpha = client->GetIndicatorAlpha();
        if (alpha <= 0.0f) {
            return;
        }
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        const float scale = size.y / 1080.0f;
        Framework::External::ImGUI::Widgets::DrawVoiceIndicator(ImGui::GetForegroundDrawList(), ImVec2(48.0f * scale, size.y - 140.0f * scale), 30.0f * scale, client->GetLocalLevel(),
            static_cast<int>(client->GetTier()) + 1, alpha);
    }

    float VoiceService::SpeakerLevel(uint64_t peerGuid, int &waves) const {
        auto *client = Client();
        if (!client || !client->IsSpeakerTalking(peerGuid)) {
            return -1.0f;
        }
        waves = std::clamp(static_cast<int>(client->GetSpeakerTier(peerGuid)) + 1, 1, 3);
        return std::clamp(client->GetSpeakerLevel(peerGuid), 0.0f, 1.0f);
    }

    void VoiceService::OnLocalTalking(bool talking) {
        if (talking != _localTalking) {
            _localTalking = talking;
            Core::Trace("voice: we %s talking", talking ? "start" : "stop");
        }
    }
} // namespace AvatarMP::Features::Voice
