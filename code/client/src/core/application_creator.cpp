#include "application.h"

#include "trace.h"

#include "game/appearance.h"
#include "game/human_look.h"
#include "game/player_clone.h"
#include "shared/rpc/set_identity.h"
#include "shared/rpc/set_look.h"

#include <gui/manager.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

// The character creator (AvatarMP/ui/creator.html in its own CEF view): species, then the Na'vi's
// body, face, hair and outfit (worn at once while chosen) or the human's skin and clothes. Opened by
// the server for a new account (Shared::RPC::OpenCreator), from F8, or the live console.
namespace AvatarMP::Core {
    extern std::string gProjectPath;


    void Application::OpenCreator(bool firstJoin) {
        _creatorWanted    = true;
        _creatorFirstJoin = _creatorFirstJoin || firstJoin;
        if (!_webStarted) {
            _webWanted = false; // started hidden by UpdateWebUi; the creator is shown once its view exists
        }
        Trace("creator: asked%s", firstJoin ? " (new account)" : "");
    }

    void Application::UpdateCreator() {
        if (!_creatorWanted || !_webStarted || _webFailed || !GetWebManager()) {
            return;
        }
        if (_creatorViewId < 0) {
            const ImVec2 size     = ImGui::GetIO().DisplaySize;
            const std::string url = Framework::GUI::Manager::ResourceURL("ui", "creator.html");
            _creatorViewId        = GetWebManager()->CreateView(url, static_cast<int>(size.x), static_cast<int>(size.y));
            if (auto *view = GetWebManager()->GetView(_creatorViewId)) {
                view->Display(false);
                view->AddEventListener("creator", [this](const std::string &payload) {
                    const size_t space = payload.find(' ');
                    std::lock_guard lock(_webEventsMutex);
                    _webEvents.emplace_back("creator." + payload.substr(0, space), space == std::string::npos ? std::string() : payload.substr(space + 1));
                });
            }
            Trace("creator: view %d on %s", _creatorViewId, url.c_str());
            return; // shown once the page says ready
        }
        if (!_creatorVisible && _creatorReady) {
            ShowCreator(true);
        }
    }

    void Application::ShowCreator(bool show) {
        auto *view = _creatorViewId >= 0 && GetWebManager() ? GetWebManager()->GetView(_creatorViewId) : nullptr;
        if (!view) {
            return;
        }
        if (show) {
            if (_webUiVisible) {
                SetWebUi(0);
            }
            SendCreatorData();
        }
        else {
            _creatorWanted    = false;
            _creatorFirstJoin = false;
        }
        _creatorVisible = show;
        view->Display(show);
        view->Focus(show);
        Trace("creator: %s", show ? "shown" : "hidden");
    }

    void Application::SendCreatorData() {
        auto *view = _creatorViewId >= 0 && GetWebManager() ? GetWebManager()->GetView(_creatorViewId) : nullptr;
        if (!view) {
            return;
        }
        nlohmann::json data;
        data["nickname"]  = std::string(_nickname);
        data["firstJoin"] = _creatorFirstJoin;
        data["species"]   = _humanShown ? "human" : "navi";
        {
            std::lock_guard lock(_identityMutex);
            data["identity"] = {{"first", _identityFirst}, {"last", _identityLast}, {"age", _identityAge}, {"clan", _identityClan}};
        }

        // Na'vi: the game's customization features (slots 0x10..0x1F) and outfit pieces (0x100 + key),
        // by slot; the current choice from the look our character wears.
        const auto catalog = Game::GetCatalog();
        Shared::Entities::PlayerLook worn = _wornLook.known ? _wornLook : _savedLook;
        if (!worn.known) {
            Game::GetLocalLook(worn);
        }
        std::map<uint32_t, nlohmann::json> groups;
        nlohmann::json chosen = nlohmann::json::object();
        for (const auto &item : catalog) {
            const bool feature = item.slot >= 0x10 && item.slot < 0x20;
            const bool outfit  = item.slot >= 0x100;
            if ((!feature && !outfit) || Game::IsRefusedItem(item.guid)) {
                continue;
            }
            auto &group = groups[item.slot];
            if (group.is_null()) {
                group           = {{"slot", std::to_string(item.slot)}, {"name", item.group}, {"outfit", outfit}, {"optional", outfit}, {"items", nlohmann::json::array()}};
            }
            group["items"].push_back({{"id", item.name}, {"label", item.uiName}});
            for (uint8_t i = 0; i < worn.itemCount; ++i) {
                if (std::memcmp(worn.items[i], item.guid, 16) == 0) {
                    chosen[std::to_string(item.slot)] = item.name;
                }
            }
        }
        nlohmann::json navi;
        navi["male"]   = worn.known ? worn.isMale != 0 : true;
        navi["face"]   = nlohmann::json::array();
        for (float value : worn.facial) {
            navi["face"].push_back(worn.known ? value : 0.5f);
        }
        navi["groups"] = nlohmann::json::array();
        for (auto &[slot, group] : groups) {
            navi["groups"].push_back(std::move(group));
        }
        navi["chosen"] = chosen;
        data["navi"]   = std::move(navi);

        // Human: the parts the game has loaded (docs/re/human_looks.md), and the last choice (F8 Human).
        if (!_humanPartsScanned) {
            _humanParts        = Game::ScanLookCatalog();
            _humanPartsScanned = true;
        }
        data["human"] = {{"skin", _humanParts.skin}, {"top", _humanParts.top}, {"bottom", _humanParts.bottom}, {"mask", _humanParts.mask}, {"hair", _humanParts.hair},
            {"chosen", {{"tone", _humanTone}, {"torso", _humanTorso}, {"top", _humanTop}, {"bottom", _humanBottom}, {"mask", _humanMask}, {"hair", _humanHair}}}};
        view->EvaluateScript("window.avatarmp && window.avatarmp.creator(" + data.dump() + ");");
    }

    // The Na'vi look the page describes ({male, face[18], chosen: {slot: item name}}).
    bool Application::LookFromCreator(const std::string &json, Shared::Entities::PlayerLook &look) {
        const auto navi = nlohmann::json::parse(json, nullptr, false);
        if (navi.is_discarded() || !navi.is_object()) {
            return false;
        }
        look           = {};
        look.known     = 1;
        look.isMale    = navi.value("male", 1) ? 1 : 0;
        const auto face = navi.value("face", nlohmann::json::array());
        for (size_t i = 0; i < face.size() && i < std::size(look.facial); ++i) {
            look.facial[i] = face[i].is_number() ? face[i].get<float>() : 0.5f;
        }
        const auto catalog = Game::GetCatalog();
        for (const auto &[slot, name] : navi.value("chosen", nlohmann::json::object()).items()) {
            if (!name.is_string() || name.get<std::string>().empty() || look.itemCount >= Shared::Entities::PlayerLook::kMaxItems) {
                continue;
            }
            const uint32_t wanted = static_cast<uint32_t>(std::strtoul(slot.c_str(), nullptr, 10));
            for (const auto &item : catalog) {
                if (item.slot == wanted && item.name == name.get<std::string>()) {
                    std::memcpy(look.items[look.itemCount++], item.guid, 16);
                    break;
                }
            }
        }
        return true;
    }

    void Application::OnCreatorEvent(const std::string &name, const std::string &arg) {
        auto *view = _creatorViewId >= 0 && GetWebManager() ? GetWebManager()->GetView(_creatorViewId) : nullptr;
        if (name == "ready") {
            _creatorReady = true;
            if (_creatorVisible) {
                SendCreatorData();
            }
            return;
        }
        if (name == "close") {
            // Previewed but not saved: back to the look we wear.
            if (_wornLook.known) {
                Game::SetMyLook(_wornLook);
            }
            ShowCreator(false);
            return;
        }
        if (name == "navi") {
            Shared::Entities::PlayerLook look;
            if (LookFromCreator(arg, look)) {
                Game::SetMyLook(look); // a preview: worn here only, not sent
            }
            return;
        }
        if (name != "save") {
            return;
        }
        const auto state = nlohmann::json::parse(arg, nullptr, false);
        bool ok          = false;
        std::string text;
        // Who the character is: to the server (it checks and keeps it), and kept here for next time.
        if (!state.is_discarded()) {
            const auto id = state.value("identity", nlohmann::json::object());
            Shared::RPC::SetIdentity identity;
            identity.firstName = id.value("first", std::string());
            identity.lastName  = id.value("last", std::string());
            identity.age       = static_cast<uint8_t>(std::clamp(id.value("age", 0), 0, 255));
            identity.clan      = state.value("species", "") == "navi" ? id.value("clan", std::string()) : std::string();
            {
                std::lock_guard lock(_identityMutex);
                _identityFirst = identity.firstName;
                _identityLast  = identity.lastName;
                _identityAge   = identity.age;
                _identityClan  = identity.clan;
            }
            if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
                net->BroadcastRPC(identity);
            }
        }
        if (!state.is_discarded() && state.value("species", "") == "navi") {
            Shared::Entities::PlayerLook look;
            if ((ok = LookFromCreator(state.value("navi", nlohmann::json::object()).dump(), look))) {
                if (_humanShown) {
                    Game::StopHumanPlayer();
                    _humanShown = false;
                }
                _wornLook  = look;
                _savedLook = look;
                if (FILE *file = std::fopen((gProjectPath + "\\look.bin").c_str(), "wb")) {
                    std::fwrite(&look, sizeof(look), 1, file);
                    std::fclose(file);
                }
                Game::SetMyLook(look);
                // The server keeps it for our account (players.db) and gives it to everyone else.
                if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
                    Shared::RPC::SetLook message;
                    message.look = look;
                    net->BroadcastRPC(message);
                }
                text = "Saved: welcome to Pandora.";
            }
        }
        else if (!state.is_discarded() && state.value("species", "") == "human") {
            const auto human = state.value("human", nlohmann::json::object());
            _humanTone       = human.value("tone", std::string("cau"));
            _humanTorso      = human.value("torso", std::string("01"));
            _humanTop        = human.value("top", std::string());
            _humanBottom     = human.value("bottom", std::string());
            _humanMask       = human.value("mask", std::string());
            _humanHair       = human.value("hair", std::string());
            std::vector<std::string> parts;
            if (!_humanMask.empty()) {
                parts.push_back(_humanMask);
            }
            parts.push_back(_humanBottom);
            parts.push_back("g_rst_upperbody_" + _humanTorso + "_" + _humanTone + "_m");
            if (!_humanTop.empty()) {
                parts.push_back(_humanTop);
            }
            if (!_humanHair.empty()) {
                parts.push_back(_humanHair);
            }
            Game::PlayHumanWithLook(parts);
            _humanShown     = true;
            _humanAppliedAt = GetTickCount64();
            if (FILE *file = std::fopen((gProjectPath + "\\human_look.txt").c_str(), "w")) {
                std::fprintf(file, "%s\n%s\n%s\n%s\n%s\n%s\n", _humanTone.c_str(), _humanTorso.c_str(), _humanTop.c_str(), _humanBottom.c_str(), _humanMask.c_str(), _humanHair.c_str());
                std::fclose(file);
            }
            ok   = true;
            text = "Your human is on the way.";
        }
        Trace("creator: saved %s: %s", state.is_discarded() ? "?" : state.value("species", "?").c_str(), ok ? "ok" : "FAILED");
        if (view) {
            view->EvaluateScript(std::string("window.avatarmp && window.avatarmp.saved(") + (ok ? "true" : "false") + ", " + nlohmann::json(text).dump() + ");");
        }
        if (ok) {
            ShowCreator(false);
        }
    }
} // namespace AvatarMP::Core
