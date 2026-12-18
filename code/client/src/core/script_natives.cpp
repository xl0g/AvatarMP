#include "script_natives.h"

#include "application.h"
#include "live_console.h"
#include "trace.h"

#include "game/appearance.h"
#include "game/customization.h"
#include "game/emotes.h"
#include "game/notifications.h"
#include "game/camera.h"
#include "game/hud.h"
#include "game/inventory_watch.h"
#include "game/server_world.h"
#include "game/human_look.h"
#include "game/forms.h"
#include "game/local_player.h"
#include "game/map_teleport.h"
#include "game/player_clone.h"
#include "game/script_calls.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace AvatarMP::Core::ScriptNatives {
    namespace {
        v8::Local<v8::Value> FromJson(v8::Isolate *isolate, const nlohmann::json &value) {
            const std::string text = value.dump();
            v8::Local<v8::String> source;
            v8::Local<v8::Value> parsed;
            if (!v8::String::NewFromUtf8(isolate, text.c_str(), v8::NewStringType::kNormal, static_cast<int>(text.size())).ToLocal(&source)
                || !v8::JSON::Parse(isolate->GetCurrentContext(), source).ToLocal(&parsed)) {
                return v8::Undefined(isolate);
            }
            return parsed;
        }

        nlohmann::json ToJson(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            v8::Local<v8::String> text;
            if (!v8::JSON::Stringify(isolate->GetCurrentContext(), value).ToLocal(&text)) {
                return {};
            }
            const v8::String::Utf8Value utf8(isolate, text);
            return nlohmann::json::parse(*utf8 ? *utf8 : "null", nullptr, false);
        }

        void Throw(v8::Isolate *isolate, const char *message) {
            isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, message).ToLocalChecked()));
        }

        // --- Character (the Na'vi) ---

        void IsReady(const v8::FunctionCallbackInfo<v8::Value> &args) {
            auto *app = gApplication.get();
            Game::LocalPlayerState local;
            args.GetReturnValue().Set(app && app->CanShowScriptViews() && Game::ReadLocalPlayer(local));
        }

        void GetCatalog(const v8::FunctionCallbackInfo<v8::Value> &args) {
            std::map<uint32_t, nlohmann::json> groups;
            for (const auto &item : Game::GetCatalog()) {
                const bool feature = item.slot >= 0x10 && item.slot < 0x20;
                const bool outfit  = item.slot >= 0x100;
                if ((!feature && !outfit) || Game::IsRefusedItem(item.guid)) {
                    continue;
                }
                auto &group = groups[item.slot];
                if (group.is_null()) {
                    group = {{"slot", std::to_string(item.slot)}, {"name", item.group}, {"outfit", outfit}, {"items", nlohmann::json::array()}};
                }
                group["items"].push_back({{"id", item.name}, {"label", item.uiName}});
            }
            nlohmann::json out = nlohmann::json::array();
            for (auto &[slot, group] : groups) {
                out.push_back(std::move(group));
            }
            args.GetReturnValue().Set(FromJson(args.GetIsolate(), out));
        }

        void GetLook(const v8::FunctionCallbackInfo<v8::Value> &args) {
            Shared::Entities::PlayerLook look;
            auto *app = gApplication.get();
            if (!(app && app->WornLook(look))) {
                Game::GetLocalLook(look);
            }
            nlohmann::json out {{"known", look.known != 0}, {"male", look.isMale != 0}, {"face", nlohmann::json::array()}, {"chosen", nlohmann::json::object()}};
            for (float value : look.facial) {
                out["face"].push_back(value);
            }
            for (const auto &item : Game::GetCatalog()) {
                for (uint8_t i = 0; i < look.itemCount; ++i) {
                    if (std::memcmp(look.items[i], item.guid, 16) == 0) {
                        out["chosen"][std::to_string(item.slot)] = item.name;
                    }
                }
            }
            args.GetReturnValue().Set(FromJson(args.GetIsolate(), out));
        }

        void SetLook(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsObject()) {
                Throw(isolate, "Character.setLook: expected {male, face, chosen}");
                return;
            }
            const auto in = ToJson(isolate, args[0]);
            if (!in.is_object()) {
                Throw(isolate, "Character.setLook: expected {male, face, chosen}");
                return;
            }
            const bool share = args.Length() < 2 || args[1]->BooleanValue(isolate);
            Shared::Entities::PlayerLook look;
            look.known  = 1;
            const auto male = in.contains("male") ? in["male"] : nlohmann::json(true);
            look.isMale     = (male.is_boolean() ? male.get<bool>() : male.is_number() ? male.get<double>() != 0.0 : true) ? 1 : 0;
            const auto face = in.contains("face") && in["face"].is_array() ? in["face"] : nlohmann::json::array();
            for (size_t i = 0; i < face.size() && i < std::size(look.facial); ++i) {
                look.facial[i] = face[i].is_number() ? face[i].get<float>() : 0.5f;
            }
            const auto catalog = Game::GetCatalog();
            const auto chosen = in.contains("chosen") && in["chosen"].is_object() ? in["chosen"] : nlohmann::json::object();
            for (const auto &[slot, name] : chosen.items()) {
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
            if (auto *app = gApplication.get()) {
                app->WearLook(look, share);
            }
        }

        // The catalog's GUID of an item by instance name (false if unknown).
        bool GuidOfItem(const std::string &name, uint8_t *guid, uint32_t *slot = nullptr) {
            for (const auto &item : Game::GetCatalog()) {
                if (item.name == name) {
                    std::memcpy(guid, item.guid, 16);
                    if (slot) {
                        *slot = item.slot;
                    }
                    return true;
                }
            }
            return false;
        }

        nlohmann::json ColorsJson(const Game::SlotColors &colors) {
            nlohmann::json out = nlohmann::json::array();
            for (const auto &c : colors.color) {
                out.push_back({c[0], c[1], c[2]});
            }
            return out;
        }

        // Character.getItemColors(item): {colors, original}: four [r, g, b] each (linear, 0..1 mostly), now and as
        // the game made them; null for an item without colours (hair, eye, skin, paint colour items have them).
        void GetItemColors(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsString()) {
                Throw(isolate, "Character.getItemColors: expected an item name");
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            uint8_t guid[16];
            Game::SlotColors now, original;
            if (!GuidOfItem(*name, guid) || !Game::ReadItemColors(guid, now, false) || !Game::ReadItemColors(guid, original, true)) {
                args.GetReturnValue().SetNull();
                return;
            }
            args.GetReturnValue().Set(FromJson(isolate, {{"colors", ColorsJson(now)}, {"original", ColorsJson(original)}}));
        }

        // Character.setItemColors(item, colors | null): that item's colours on this game (null: the game's), shown
        // at once on every character wearing it (game/customization.h RefreshWorn). True if done.
        void SetItemColors(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 2 || !args[0]->IsString()) {
                Throw(isolate, "Character.setItemColors: expected (item name, colors or null)");
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            uint8_t guid[16];
            if (!GuidOfItem(*name, guid)) {
                args.GetReturnValue().Set(false);
                return;
            }
            bool ok = false;
            if (args[1]->IsNullOrUndefined()) {
                ok = Game::WriteItemColors(guid, nullptr);
            }
            else {
                const auto in = ToJson(isolate, args[1]);
                Game::SlotColors colors;
                if (!Game::ReadItemColors(guid, colors, false)) {
                    args.GetReturnValue().Set(false);
                    return;
                }
                colors.hasRoughness = false;
                for (size_t c = 0; in.is_array() && c < in.size() && c < 4; ++c) {
                    for (size_t k = 0; in[c].is_array() && k < in[c].size() && k < 3; ++k) {
                        if (in[c][k].is_number()) {
                            colors.color[c][k] = std::clamp(in[c][k].get<float>(), 0.0f, 4.0f);
                        }
                    }
                }
                ok = Game::WriteItemColors(guid, &colors);
            }
            args.GetReturnValue().Set(ok);
        }

        // --- Forms (game/forms.h, docs/design/forms.md) ---

        // Character.setForm(name | null, {flying, scale}?) -> a line saying what happens: an NPC config (or
        // a short name: "amp", "hexapede", "banshee"...) played instead of the Na'vi; null or "": the Na'vi.
        void SetForm(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || args[0]->IsNullOrUndefined() || (args[0]->IsString() && args[0].As<v8::String>()->Length() == 0)) {
                Game::StopForm();
                args.GetReturnValue().Set(v8::String::NewFromUtf8Literal(isolate, "back to the Na'vi"));
                return;
            }
            if (!args[0]->IsString()) {
                Throw(isolate, "Character.setForm: expected (name | null, {flying, scale}?)");
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            const auto options = args.Length() > 1 && args[1]->IsObject() ? ToJson(isolate, args[1]) : nlohmann::json::object();
            int flying         = -1;
            float scale        = 0.0f;
            if (const auto it = options.find("flying"); it != options.end() && it->is_boolean()) {
                flying = it->get<bool>() ? 1 : 0;
            }
            if (const auto it = options.find("scale"); it != options.end() && it->is_number()) {
                scale = std::clamp(it->get<float>(), 0.0f, 4.0f);
            }
            const std::string line = Game::PlayForm(*name ? *name : "", flying, scale);
            if (auto *app = gApplication.get(); app && Game::FormActive()) {
                app->ForgetHuman(); // the form took over from Human.play (PlayForm let the human go)
            }
            args.GetReturnValue().Set(v8::String::NewFromUtf8(isolate, line.c_str()).ToLocalChecked());
        }

        // Character.getForm() -> the config played, or null for the Na'vi.
        void GetForm(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const std::string config = Game::CurrentFormConfig();
            if (config.empty()) {
                args.GetReturnValue().SetNull();
                return;
            }
            args.GetReturnValue().Set(v8::String::NewFromUtf8(args.GetIsolate(), config.c_str()).ToLocalChecked());
        }

        // --- Emotes (game/emotes.h, docs/re/emotes.md) ---

        // An emote name or number made safe for a console line: letters, digits, spaces, _ ' -; or empty.
        std::string EmoteWord(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            std::string text;
            if (value->IsNumber()) {
                text = std::to_string(static_cast<long long>(value.As<v8::Number>()->Value()));
            }
            else if (value->IsString()) {
                const v8::String::Utf8Value utf8(isolate, value);
                text = *utf8 ? *utf8 : "";
            }
            if (text.empty() || text.size() > 63 || !std::all_of(text.begin(), text.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '_' || c == '\'' || c == '-'; })) {
                return {};
            }
            return text;
        }

        // Character.getEmotes() -> [{n, name, image, category}]: the game's emotes, in its order.
        void GetEmotes(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            auto context         = isolate->GetCurrentContext();
            const auto list      = Game::ListEmotes();
            auto out             = v8::Array::New(isolate, static_cast<int>(list.size()));
            for (size_t i = 0; i < list.size(); ++i) {
                auto item = v8::Object::New(isolate);
                item->Set(context, v8::String::NewFromUtf8Literal(isolate, "n"), v8::Integer::New(isolate, static_cast<int>(i))).Check();
                item->Set(context, v8::String::NewFromUtf8Literal(isolate, "name"), v8::String::NewFromUtf8(isolate, list[i].name.c_str()).ToLocalChecked()).Check();
                item->Set(context, v8::String::NewFromUtf8Literal(isolate, "image"), v8::String::NewFromUtf8(isolate, list[i].image.c_str()).ToLocalChecked()).Check();
                item->Set(context, v8::String::NewFromUtf8Literal(isolate, "category"), v8::Integer::NewFromUnsigned(isolate, list[i].category)).Check();
                out->Set(context, static_cast<uint32_t>(i), item).Check();
            }
            args.GetReturnValue().Set(out);
        }

        // Character.playEmote(name | n, {loop}?) -> false for a name that cannot be one: the character plays
        // that emote (its number or name in getEmotes); the game's own rules stop it (moving, a hit...).
        // Every other player sees it (PlayerEntity::emote).
        void PlayEmote(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate   = args.GetIsolate();
            const std::string word = args.Length() > 0 ? EmoteWord(isolate, args[0]) : std::string();
            if (word.empty()) {
                args.GetReturnValue().Set(false);
                return;
            }
            const auto options = args.Length() > 1 && args[1]->IsObject() ? ToJson(isolate, args[1]) : nlohmann::json::object();
            const auto loop    = options.find("loop");
            // On the main thread, as the console's emotes play.
            Core::LiveConsole::Submit("emotes play " + word + (loop != options.end() && loop->is_boolean() && loop->get<bool>() ? " loop" : ""));
            args.GetReturnValue().Set(true);
        }

        // Character.stopEmote()
        void StopEmote(const v8::FunctionCallbackInfo<v8::Value> &args) {
            Core::LiveConsole::Submit("emotes stop");
            args.GetReturnValue().Set(true);
        }

        // --- Human ---

        void GetParts(const v8::FunctionCallbackInfo<v8::Value> &args) {
            const auto parts = Game::ScanLookCatalog();
            args.GetReturnValue().Set(FromJson(args.GetIsolate(),
                {{"skin", parts.skin}, {"top", parts.top}, {"bottom", parts.bottom}, {"mask", parts.mask}, {"hair", parts.hair}, {"head", Game::LookCatalogHeads()}}));
        }

        void Play(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsArray()) {
                Throw(isolate, "Human.play: expected an array of part names");
                return;
            }
            std::vector<std::string> parts;
            for (const auto &part : ToJson(isolate, args[0])) {
                if (part.is_string() && !part.get<std::string>().empty()) {
                    parts.push_back(part.get<std::string>());
                }
            }
            if (auto *app = gApplication.get()) {
                app->PlayHuman(parts);
            }
        }

        void Stop(const v8::FunctionCallbackInfo<v8::Value> &) {
            if (auto *app = gApplication.get()) {
                app->PlayHuman({});
            }
        }

        void IsPlaying(const v8::FunctionCallbackInfo<v8::Value> &args) {
            auto *app = gApplication.get();
            args.GetReturnValue().Set(app && app->IsPlayingHuman());
        }

        // --- Camera ---

        // Camera.portrait(on, {distance, height, side}?)
        void Portrait(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            const bool on        = args.Length() > 0 && args[0]->BooleanValue(isolate);
            const auto options   = args.Length() > 1 && args[1]->IsObject() ? ToJson(isolate, args[1]) : nlohmann::json::object();
            const auto number    = [&](const char *key, float fallback, float low, float high) {
                const auto it = options.find(key);
                return it != options.end() && it->is_number() ? std::clamp(it->get<float>(), low, high) : fallback;
            };
            Game::SetPortraitCamera(on, number("distance", 4.0f, 0.3f, 20.0f), number("height", 1.6f, -2.0f, 10.0f), number("side", 0.0f, -10.0f, 10.0f), number("look", -1.0f, -1.0f, 10.0f),
                number("orbit", 0.0f, -100.0f, 100.0f));
        }

        // --- Hud (the game's own) ---

        bool gHudVisible = true; // as scripts last set it (the server's "hud" rule sets it on join too)

        void HudSetVisible(const v8::FunctionCallbackInfo<v8::Value> &args) {
            gHudVisible = args.Length() > 0 && args[0]->BooleanValue(args.GetIsolate());
            Game::SetHudHidden(!gHudVisible);
        }

        void HudIsVisible(const v8::FunctionCallbackInfo<v8::Value> &args) {
            args.GetReturnValue().Set(gHudVisible);
        }

        // Hud.setPiece(name, enabled): false when the game has no piece of that name.
        void HudSetPiece(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 2 || !args[0]->IsString()) {
                Throw(isolate, "Hud.setPiece: expected (name, enabled)");
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            args.GetReturnValue().Set(Game::SetHudPiece(*name, args[1]->BooleanValue(isolate)));
        }

        // Hud.setNotification(type, enabled) -> false for an unknown type: one kind of the game's popups
        // off ("RecipeUnlocked", "SkillPointIncrease", "ItemReceived"..., docs/re/hud_popups.md 5), or given
        // back to the game's own setting. Hud.setVisible(false) already turns off the ones it does not cover.
        void HudSetNotification(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 2 || !args[0]->IsString()) {
                args.GetReturnValue().Set(false);
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            args.GetReturnValue().Set(*name && Game::SetNotificationEnabled(*name, args[1]->BooleanValue(isolate)));
        }

        // --- Inventory (game/inventory_watch.h) ---

        // Inventory.captureHarvest(on): what harvesting gives reported to scripts (Inventory.takeHarvests);
        // the game keeps it as well.
        void CaptureHarvest(const v8::FunctionCallbackInfo<v8::Value> &args) {
            Game::SetHarvestCapture(args.Length() > 0 && args[0]->BooleanValue(args.GetIsolate()) ? 1 : 0);
        }

        // Inventory.takeHarvests() -> [{item, count}] harvested since the last call.
        void TakeHarvests(const v8::FunctionCallbackInfo<v8::Value> &args) {
            nlohmann::json list = nlohmann::json::array();
            for (const auto &h : Game::TakeHarvests()) {
                list.push_back({{"item", h.item}, {"count", h.count}});
            }
            args.GetReturnValue().Set(FromJson(args.GetIsolate(), list));
        }

        // Inventory.call(op, args?) -> what the game module answers (Game::InventoryCall, JSON text parsed):
        // new operations are added there, without a core change.
        void InventoryCallNative(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsString()) {
                Throw(isolate, "Inventory.call: expected (op, args?)");
                return;
            }
            const v8::String::Utf8Value op(isolate, args[0]);
            const std::string json = args.Length() > 1 && !args[1]->IsUndefined() ? ToJson(isolate, args[1]).dump() : "null";
            const auto answer      = nlohmann::json::parse(Game::InventoryCall(*op ? *op : "", json), nullptr, false);
            args.GetReturnValue().Set(FromJson(isolate, answer.is_discarded() ? nlohmann::json() : answer));
        }

        // WorldMap.teleportToMarker() (not "Map": JavaScript's own) -> a line saying what happens: our character teleported to the map's
        // waypoint or last marker, on the ground (game/map_teleport.h).
        void TeleportToMarker(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            args.GetReturnValue().Set(v8::String::NewFromUtf8(isolate, Game::RequestMapTeleport().c_str()).ToLocalChecked());
        }

        // Native.call(name, text) -> text: a call into the game module by name (game/script_calls.h), so that new
        // calls come with a reload of that module, not a new core.
        void NativeCall(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            if (args.Length() < 1 || !args[0]->IsString()) {
                Throw(isolate, "Native.call: expected (name, text)");
                return;
            }
            const v8::String::Utf8Value name(isolate, args[0]);
            std::string arg;
            if (args.Length() > 1 && args[1]->IsString()) {
                const v8::String::Utf8Value text(isolate, args[1]);
                arg.assign(*text, text.length());
            }
            const std::string out = Game::ScriptCall(*name, arg);
            args.GetReturnValue().Set(v8::String::NewFromUtf8(isolate, out.data(), v8::NewStringType::kNormal, static_cast<int>(out.size())).ToLocalChecked());
        }

        // No C++ exception may leave a native: unwinding through V8 and the CEF pump that runs it left
        // CEF broken for the session (every later pump faulted at libcef+4bf1d88). A JS error instead.
        template <v8::FunctionCallback Native>
        void Guarded(const v8::FunctionCallbackInfo<v8::Value> &args) {
            try {
                Native(args);
            }
            catch (const std::exception &e) {
                Trace("scripting: a native threw: %s", e.what());
                Throw(args.GetIsolate(), e.what());
            }
            catch (...) {
                Trace("scripting: a native threw");
                Throw(args.GetIsolate(), "native error");
            }
        }

        void Object(v8::Isolate *isolate, v8::Local<v8::Context> context, const char *name, std::initializer_list<std::pair<const char *, v8::FunctionCallback>> methods) {
            v8::Local<v8::Object> object = v8::Object::New(isolate);
            for (const auto &[method, callback] : methods) {
                object->Set(context, v8::String::NewFromUtf8(isolate, method).ToLocalChecked(), v8::FunctionTemplate::New(isolate, callback)->GetFunction(context).ToLocalChecked()).Check();
            }
            context->Global()->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), object).Check();
        }
    } // namespace

    void Register(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        Object(isolate, context, "Character", {{"isReady", Guarded<IsReady>}, {"getCatalog", Guarded<GetCatalog>}, {"getLook", Guarded<GetLook>}, {"setLook", Guarded<SetLook>},
            {"getItemColors", Guarded<GetItemColors>}, {"setItemColors", Guarded<SetItemColors>}, {"setForm", Guarded<SetForm>}, {"getForm", Guarded<GetForm>},
            {"getEmotes", Guarded<GetEmotes>}, {"playEmote", Guarded<PlayEmote>}, {"stopEmote", Guarded<StopEmote>}});
        Object(isolate, context, "Human", {{"getParts", Guarded<GetParts>}, {"play", Guarded<Play>}, {"stop", Guarded<Stop>}, {"isPlaying", Guarded<IsPlaying>}});
        Object(isolate, context, "Camera", {{"portrait", Guarded<Portrait>}});
        Object(isolate, context, "Hud", {{"setVisible", Guarded<HudSetVisible>}, {"isVisible", Guarded<HudIsVisible>}, {"setPiece", Guarded<HudSetPiece>}, {"setNotification", Guarded<HudSetNotification>}});
        Object(isolate, context, "Inventory", {{"captureHarvest", Guarded<CaptureHarvest>}, {"takeHarvests", Guarded<TakeHarvests>}, {"call", Guarded<InventoryCallNative>}});
        Object(isolate, context, "WorldMap", {{"teleportToMarker", Guarded<TeleportToMarker>}});
        Object(isolate, context, "Native", {{"call", Guarded<NativeCall>}});
        Trace("scripting: Character, Human, Camera, Hud, Inventory and WorldMap natives registered");
    }
} // namespace AvatarMP::Core::ScriptNatives
