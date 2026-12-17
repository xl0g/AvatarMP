#include <utils/safe_win32.h>

#include "script_ui.h"

#include "core/trace.h"
#include "game/appearance.h"
#include "core/live_console.h"
#include "game/camera.h"
#include "game/player_clone.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP::Features::ScriptUi {
    namespace {
        using json = nlohmann::json;

        struct Toast {
            std::string text;
            ImU32 color = IM_COL32(255, 255, 255, 255);
            ULONGLONG until = 0;
        };
        struct Center {
            std::string text, subtitle;
            ImU32 color     = IM_COL32(255, 255, 255, 255);
            ULONGLONG until = 0;
        };
        struct TextPiece {
            std::string text;
            float x = 0.5f, y = 0.1f, size = 24.0f;
            ImU32 color = IM_COL32(255, 255, 255, 255);
            int align   = 0; // -1 left, 0 centre, 1 right
        };
        struct Marker {
            float position[3] {};
            std::string text;
            ImU32 color = IM_COL32(54, 208, 240, 255);
            float range = 500.0f;
        };
        struct Scoreboard {
            std::string title;
            std::vector<std::string> columns;
            std::vector<std::vector<std::string>> rows;
            bool set     = false;
            bool visible = false;
        };

        std::mutex gMutex;
        std::deque<Toast> gToasts;
        Center gCenter;
        std::map<std::string, TextPiece> gTexts;
        ULONGLONG gTimerEnd = 0;
        bool gTimerOn       = false;
        std::string gTimerLabel;
        std::map<std::string, Marker> gMarkers;
        Scoreboard gScoreboard;

        constexpr size_t kMaxToasts  = 6;
        constexpr size_t kMaxPieces  = 64;
        constexpr size_t kMaxText    = 512;

        std::string Clip(std::string text) {
            if (text.size() > kMaxText) {
                text.resize(kMaxText);
            }
            return text;
        }

        // A value as text: strings as they are, anything else as JSON.
        std::string AsText(const json &value) {
            return value.is_string() ? value.get<std::string>() : value.is_null() ? std::string() : value.dump();
        }

        float Num(const json &options, const char *key, float fallback, float low, float high) {
            if (!options.is_object()) {
                return fallback;
            }
            const auto it = options.find(key);
            return it != options.end() && it->is_number() ? std::clamp(it->get<float>(), low, high) : fallback;
        }

        std::string Str(const json &options, const char *key) {
            if (!options.is_object()) {
                return {};
            }
            const auto it = options.find(key);
            return it != options.end() ? Clip(AsText(*it)) : std::string();
        }

        ImU32 Color(const json &options, ImU32 fallback) {
            if (!options.is_object() || !options.contains("color")) {
                return fallback;
            }
            const json &c = options["color"];
            int r = 255, g = 255, b = 255, a = 255;
            if (c.is_string()) {
                const std::string text = c.get<std::string>();
                unsigned int v = 0;
                if (text.size() == 7 && text[0] == '#' && std::sscanf(text.c_str() + 1, "%6x", &v) == 1) {
                    r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
                }
                else if (text.size() == 9 && text[0] == '#' && std::sscanf(text.c_str() + 1, "%8x", &v) == 1) {
                    r = (v >> 24) & 255, g = (v >> 16) & 255, b = (v >> 8) & 255, a = v & 255;
                }
                else {
                    return fallback;
                }
            }
            else if (c.is_array() && c.size() >= 3) {
                const auto part = [&](size_t i, int def) {
                    return i < c.size() && c[i].is_number() ? std::clamp(static_cast<int>(c[i].get<double>()), 0, 255) : def;
                };
                r = part(0, 255), g = part(1, 255), b = part(2, 255), a = part(3, 255);
            }
            else if (c.is_number()) {
                const auto v = static_cast<uint32_t>(c.get<double>());
                r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
            }
            else {
                return fallback;
            }
            return IM_COL32(r, g, b, a);
        }

        bool Position(const json &value, float out[3]) {
            for (int i = 0; i < 3; ++i) {
                const json *v = value.is_array() && value.size() >= 3 ? &value[i] : value.is_object() && value.contains(std::string(1, static_cast<char>('x' + i))) ? &value[std::string(1, static_cast<char>('x' + i))] : nullptr;
                if (!v || !v->is_number() || !std::isfinite(v->get<double>())) {
                    return false;
                }
                out[i] = v->get<float>();
            }
            return true;
        }

        const json &At(const json &args, size_t i) {
            static const json kNull;
            return args.is_array() && i < args.size() ? args[i] : kNull;
        }

        void Give(const json &list) {
            if (!list.is_array()) {
                return;
            }
            const auto armory  = Game::GetArmory();
            const auto catalog = Game::GetCatalog();
            std::vector<std::pair<std::string, int>> items;
            for (const auto &entry : list) {
                const std::string name = entry.is_array() && !entry.empty() ? AsText(entry[0]) : AsText(entry);
                const int count        = entry.is_array() && entry.size() > 1 && entry[1].is_number() ? std::clamp(static_cast<int>(entry[1].get<double>()), 1, 100000) : 1;
                bool found             = false;
                for (const auto *source : {&armory, &catalog}) {
                    for (const auto &item : *source) {
                        if (item.name == name) {
                            items.emplace_back(std::string(reinterpret_cast<const char *>(item.guid), 16), count);
                            found = true;
                            break;
                        }
                    }
                    if (found) {
                        break;
                    }
                }
                if (!found) {
                    Core::Trace("script ui: give: no item named %s", name.c_str());
                }
            }
            if (!items.empty()) {
                Game::GiveToMe(items);
            }
        }

        // Under gMutex.
        void Do(const std::string &op, const json &args) {
            const ULONGLONG now = GetTickCount64();
            if (op == "ui.notify") {
                const json &options = At(args, 1);
                gToasts.push_back({Clip(AsText(At(args, 0))), Color(options, IM_COL32(255, 255, 255, 255)), now + static_cast<ULONGLONG>(Num(options, "duration", 4.0f, 0.5f, 60.0f) * 1000.0f)});
                while (gToasts.size() > kMaxToasts) {
                    gToasts.pop_front();
                }
            }
            else if (op == "ui.center") {
                const json &options = At(args, 1);
                gCenter = {Clip(AsText(At(args, 0))), Str(options, "subtitle"), Color(options, IM_COL32(255, 255, 255, 255)),
                    now + static_cast<ULONGLONG>(Num(options, "duration", 3.0f, 0.5f, 60.0f) * 1000.0f)};
            }
            else if (op == "ui.text") {
                const std::string id = Clip(AsText(At(args, 0)));
                if (id.empty() || (!gTexts.count(id) && gTexts.size() >= kMaxPieces)) {
                    return;
                }
                const json &options = At(args, 2);
                TextPiece piece;
                piece.text  = Clip(AsText(At(args, 1)));
                piece.x     = Num(options, "x", 0.5f, 0.0f, 1.0f);
                piece.y     = Num(options, "y", 0.1f, 0.0f, 1.0f);
                piece.size  = Num(options, "size", 24.0f, 8.0f, 128.0f);
                piece.color = Color(options, piece.color);
                const std::string align = Str(options, "align");
                piece.align = align == "left" ? -1 : align == "right" ? 1 : 0;
                gTexts[id]  = std::move(piece);
            }
            else if (op == "ui.hideText") {
                gTexts.erase(AsText(At(args, 0)));
            }
            else if (op == "ui.timer") {
                const json &seconds = At(args, 0);
                gTimerOn            = seconds.is_number() && seconds.get<double>() > 0.0;
                gTimerEnd           = gTimerOn ? now + static_cast<ULONGLONG>(std::min(seconds.get<double>(), 86400.0) * 1000.0) : 0;
                gTimerLabel         = Str(At(args, 1), "label");
            }
            else if (op == "ui.marker") {
                const std::string id = Clip(AsText(At(args, 0)));
                Marker marker;
                if (id.empty() || !Position(At(args, 1), marker.position) || (!gMarkers.count(id) && gMarkers.size() >= kMaxPieces)) {
                    return;
                }
                const json &options = At(args, 2);
                marker.text  = Str(options, "text");
                marker.color = Color(options, marker.color);
                marker.range = Num(options, "range", 500.0f, 1.0f, 10000.0f);
                gMarkers[id] = std::move(marker);
            }
            else if (op == "ui.removeMarker") {
                gMarkers.erase(AsText(At(args, 0)));
            }
            else if (op == "ui.scoreboard") {
                const json &data   = At(args, 0);
                const bool visible = gScoreboard.visible;
                gScoreboard        = {};
                gScoreboard.visible = visible;
                if (!data.is_object()) {
                    gScoreboard.visible = false;
                    return;
                }
                gScoreboard.set   = true;
                gScoreboard.title = Str(data, "title");
                if (data.contains("columns") && data["columns"].is_array()) {
                    for (const auto &c : data["columns"]) {
                        if (gScoreboard.columns.size() < 8) {
                            gScoreboard.columns.push_back(Clip(AsText(c)));
                        }
                    }
                }
                if (data.contains("rows") && data["rows"].is_array()) {
                    for (const auto &row : data["rows"]) {
                        if (!row.is_array() || gScoreboard.rows.size() >= 32) {
                            continue;
                        }
                        std::vector<std::string> cells;
                        for (const auto &cell : row) {
                            if (cells.size() < 8) {
                                cells.push_back(Clip(AsText(cell)));
                            }
                        }
                        gScoreboard.rows.push_back(std::move(cells));
                    }
                }
                if (data.contains("visible") && data["visible"].is_boolean()) {
                    gScoreboard.visible = data["visible"].get<bool>();
                }
            }
            else if (op == "ui.showScoreboard") {
                const json &on      = At(args, 0);
                gScoreboard.visible = on.is_boolean() ? on.get<bool>() : on.is_number() ? on.get<double>() != 0.0 : false;
            }
            else if (op == "ui.clear") {
                gToasts.clear();
                gCenter = {};
                gTexts.clear();
                gTimerOn = false;
                gMarkers.clear();
                gScoreboard = {};
            }
        }

        // --- Natives ---

        json ArgsOf(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            auto context         = isolate->GetCurrentContext();
            auto array           = v8::Array::New(isolate, args.Length());
            for (int i = 0; i < args.Length(); ++i) {
                array->Set(context, static_cast<uint32_t>(i), args[i]).Check();
            }
            v8::Local<v8::String> text;
            if (!v8::JSON::Stringify(context, array).ToLocal(&text)) {
                return json::array();
            }
            const v8::String::Utf8Value utf8(isolate, text);
            json parsed = json::parse(*utf8 ? *utf8 : "[]", nullptr, false);
            return parsed.is_discarded() ? json::array() : parsed;
        }

        void Call(const v8::FunctionCallbackInfo<v8::Value> &args) {
            v8::Isolate *isolate = args.GetIsolate();
            try {
                const v8::String::Utf8Value op(isolate, args.Data());
                const json list = ArgsOf(args);
                std::lock_guard lock(gMutex);
                Do(*op ? *op : "", list);
            }
            catch (const std::exception &e) {
                // No C++ exception may leave a native (core/script_natives.cpp Guarded).
                isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, e.what()).ToLocalChecked()));
            }
        }

        // --- Drawing ---

        void Shadowed(ImDrawList *draw, ImFont *font, float size, ImVec2 at, ImU32 color, const char *text) {
            const int alpha = (color >> IM_COL32_A_SHIFT) & 0xFF;
            draw->AddText(font, size, ImVec2(at.x + 2.0f, at.y + 2.0f), IM_COL32(0, 0, 0, alpha * 3 / 4), text);
            draw->AddText(font, size, at, color, text);
        }

        ImU32 Faded(ImU32 color, float alpha) {
            const int a = static_cast<int>(((color >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(alpha, 0.0f, 1.0f));
            return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
        }
    } // namespace

    void Register(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        auto ui = v8::Object::New(isolate);
        const std::pair<const char *, const char *> calls[] {{"notify", "ui.notify"}, {"centerMessage", "ui.center"}, {"showText", "ui.text"}, {"hideText", "ui.hideText"},
            {"timer", "ui.timer"}, {"marker", "ui.marker"}, {"removeMarker", "ui.removeMarker"}, {"scoreboard", "ui.scoreboard"}, {"showScoreboard", "ui.showScoreboard"},
            {"clear", "ui.clear"}};
        for (const auto &[name, op] : calls) {
            auto data = v8::String::NewFromUtf8(isolate, op).ToLocalChecked();
            ui->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), v8::FunctionTemplate::New(isolate, Call, data)->GetFunction(context).ToLocalChecked()).Check();
        }
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "UI"), ui).Check();
    }

    void Apply(const std::string &op, const std::string &argsJson) {
        try {
            const json args = json::parse(argsJson, nullptr, false);
            if (args.is_discarded() || !args.is_array()) {
                return;
            }
            if (op == "give") {
                Give(args);
                return;
            }
            if (op == "form") {
                // Players.setForm (docs/design/forms.md): [name | null, {flying, scale}?], played by our game. Run as
                // the console's `form` on the main thread (this handler may not be on it).
                std::string line = "form off";
                if (!args.empty() && args[0].is_string() && !args[0].get<std::string>().empty()) {
                    const std::string name = args[0].get<std::string>();
                    if (name.size() > 63 || !std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '\''; })) {
                        Core::Trace("script ui: form: '%s' refused", name.c_str());
                        return;
                    }
                    line = "form " + name;
                    if (args.size() > 1 && args[1].is_object()) {
                        if (const auto it = args[1].find("flying"); it != args[1].end() && it->is_boolean()) {
                            line += it->get<bool>() ? " flying" : " ground";
                        }
                        if (const auto it = args[1].find("scale"); it != args[1].end() && it->is_number()) {
                            char scale[32];
                            std::snprintf(scale, sizeof(scale), " %.3f", std::clamp(it->get<double>(), 0.0, 4.0));
                            line += scale;
                        }
                    }
                }
                Core::LiveConsole::Submit(line);
                Core::Trace("script ui: %s (server)", line.c_str());
                return;
            }
            if (op == "emote") {
                // Players.playEmote / stopEmote (docs/re/emotes.md): [name | n | null, {loop}?], as the console's
                // emotes play / stop on the main thread.
                std::string line = "emotes stop";
                if (!args.empty() && (args[0].is_string() || args[0].is_number_integer())) {
                    const std::string word = args[0].is_string() ? args[0].get<std::string>() : std::to_string(args[0].get<long long>());
                    if (word.empty() || word.size() > 63 || !std::all_of(word.begin(), word.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '_' || c == '\'' || c == '-'; })) {
                        Core::Trace("script ui: emote: '%s' refused", word.c_str());
                        return;
                    }
                    line = "emotes play " + word;
                    if (args.size() > 1 && args[1].is_object()) {
                        if (const auto it = args[1].find("loop"); it != args[1].end() && it->is_boolean() && it->get<bool>()) {
                            line += " loop";
                        }
                    }
                }
                Core::LiveConsole::Submit(line);
                Core::Trace("script ui: %s (server)", line.c_str());
                return;
            }
            if (op.rfind("ui.", 0) == 0) {
                std::lock_guard lock(gMutex);
                Do(op, args);
            }
        }
        catch (const std::exception &e) {
            Core::Trace("script ui: %s: %s", op.c_str(), e.what());
        }
    }

    void Draw() {
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        if (screen.x < 1.0f || screen.y < 1.0f) {
            return;
        }
        const float scale   = screen.y / 1080.0f;
        ImDrawList *draw    = ImGui::GetForegroundDrawList();
        ImFont *font        = ImGui::GetFont();
        const ULONGLONG now = GetTickCount64();
        std::lock_guard lock(gMutex);

        // 3D markers, behind the rest.
        for (const auto &[id, marker] : gMarkers) {
            float x = 0.0f, y = 0.0f, depth = 0.0f;
            if (!Game::WorldToScreen(marker.position, screen.x, screen.y, x, y, depth) || depth > marker.range) {
                continue;
            }
            const float r = 8.0f * scale;
            draw->AddQuadFilled(ImVec2(x, y - r), ImVec2(x + r, y), ImVec2(x, y + r), ImVec2(x - r, y), marker.color);
            draw->AddQuad(ImVec2(x, y - r), ImVec2(x + r, y), ImVec2(x, y + r), ImVec2(x - r, y), IM_COL32(0, 0, 0, 200), 1.5f);
            char distance[32];
            std::snprintf(distance, sizeof(distance), "%.0f m", depth);
            const std::string label = marker.text.empty() ? std::string(distance) : marker.text + "  " + distance;
            const float size        = 18.0f * scale;
            const ImVec2 extent     = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label.c_str());
            Shadowed(draw, font, size, ImVec2(x - extent.x * 0.5f, y - r - extent.y - 4.0f * scale), IM_COL32(255, 255, 255, 230), label.c_str());
        }

        // Texts placed by scripts.
        for (const auto &[id, piece] : gTexts) {
            const float size    = piece.size * scale;
            const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, piece.text.c_str());
            const float x       = piece.x * screen.x - (piece.align == 0 ? extent.x * 0.5f : piece.align > 0 ? extent.x : 0.0f);
            Shadowed(draw, font, size, ImVec2(x, piece.y * screen.y), piece.color, piece.text.c_str());
        }

        // The countdown, top centre.
        if (gTimerOn) {
            const long long left = gTimerEnd > now ? static_cast<long long>((gTimerEnd - now + 999) / 1000) : 0;
            char clock[32];
            std::snprintf(clock, sizeof(clock), "%lld:%02lld", left / 60, left % 60);
            const std::string line = gTimerLabel.empty() ? std::string(clock) : gTimerLabel + "  " + clock;
            const float size       = 32.0f * scale;
            const ImVec2 extent    = font->CalcTextSizeA(size, FLT_MAX, 0.0f, line.c_str());
            const ImVec2 at(screen.x * 0.5f - extent.x * 0.5f, 28.0f * scale);
            draw->AddRectFilled(ImVec2(at.x - 14.0f * scale, at.y - 6.0f * scale), ImVec2(at.x + extent.x + 14.0f * scale, at.y + extent.y + 6.0f * scale), IM_COL32(6, 14, 22, 170), 8.0f * scale);
            Shadowed(draw, font, size, at, left <= 10 ? IM_COL32(255, 120, 90, 255) : IM_COL32(255, 255, 255, 255), line.c_str());
        }

        // The big centred message.
        if (!gCenter.text.empty() && now < gCenter.until) {
            const float fade    = std::min(1.0f, static_cast<float>(gCenter.until - now) / 500.0f);
            const float size    = 56.0f * scale;
            const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, gCenter.text.c_str());
            Shadowed(draw, font, size, ImVec2(screen.x * 0.5f - extent.x * 0.5f, screen.y * 0.3f), Faded(gCenter.color, fade), gCenter.text.c_str());
            if (!gCenter.subtitle.empty()) {
                const float small    = 26.0f * scale;
                const ImVec2 subSize = font->CalcTextSizeA(small, FLT_MAX, 0.0f, gCenter.subtitle.c_str());
                Shadowed(draw, font, small, ImVec2(screen.x * 0.5f - subSize.x * 0.5f, screen.y * 0.3f + extent.y + 8.0f * scale), Faded(IM_COL32(220, 230, 235, 255), fade), gCenter.subtitle.c_str());
            }
        }

        // Toasts, top right, the newest at the bottom.
        while (!gToasts.empty() && now >= gToasts.front().until) {
            gToasts.pop_front();
        }
        float y = 90.0f * scale;
        for (const auto &toast : gToasts) {
            const float fade    = std::min(1.0f, static_cast<float>(toast.until - now) / 400.0f);
            const float size    = 20.0f * scale;
            const float width   = 380.0f * scale;
            const ImVec2 extent = font->CalcTextSizeA(size, width, width, toast.text.c_str());
            const ImVec2 from(screen.x - width - 40.0f * scale, y);
            const ImVec2 to(screen.x - 20.0f * scale, y + extent.y + 20.0f * scale);
            draw->AddRectFilled(from, to, IM_COL32(6, 14, 22, static_cast<int>(200 * fade)), 6.0f * scale);
            draw->AddRectFilled(from, ImVec2(from.x + 4.0f * scale, to.y), Faded(IM_COL32(54, 208, 240, 255), fade), 6.0f * scale);
            draw->AddText(font, size, ImVec2(from.x + 14.0f * scale, from.y + 10.0f * scale), Faded(toast.color, fade), toast.text.c_str(), nullptr, width);
            y = to.y + 8.0f * scale;
        }

        // The scoreboard, centred.
        if (gScoreboard.set && gScoreboard.visible) {
            const float size  = 20.0f * scale;
            const float title = 28.0f * scale;
            const float pad   = 16.0f * scale;
            const float rowH  = size + 8.0f * scale;
            const size_t columns = std::max<size_t>(gScoreboard.columns.size(), 1);
            std::vector<float> widths(columns, 60.0f * scale);
            const auto measure = [&](const std::vector<std::string> &cells) {
                for (size_t i = 0; i < cells.size() && i < columns; ++i) {
                    widths[i] = std::max(widths[i], font->CalcTextSizeA(size, FLT_MAX, 0.0f, cells[i].c_str()).x + 24.0f * scale);
                }
            };
            measure(gScoreboard.columns);
            for (const auto &row : gScoreboard.rows) {
                measure(row);
            }
            float tableW = 0.0f;
            for (const float w : widths) {
                tableW += w;
            }
            tableW               = std::max(tableW, font->CalcTextSizeA(title, FLT_MAX, 0.0f, gScoreboard.title.c_str()).x);
            const float tableH   = title + 12.0f * scale + rowH * static_cast<float>(gScoreboard.rows.size() + 1);
            const ImVec2 from(screen.x * 0.5f - tableW * 0.5f - pad, screen.y * 0.5f - tableH * 0.5f - pad);
            const ImVec2 to(screen.x * 0.5f + tableW * 0.5f + pad, screen.y * 0.5f + tableH * 0.5f + pad);
            draw->AddRectFilled(from, to, IM_COL32(6, 14, 22, 215), 10.0f * scale);
            draw->AddRect(from, to, IM_COL32(54, 208, 240, 160), 10.0f * scale, 0, 1.5f);
            float cy = from.y + pad;
            Shadowed(draw, font, title, ImVec2(from.x + pad, cy), IM_COL32(255, 255, 255, 255), gScoreboard.title.c_str());
            cy += title + 12.0f * scale;
            const auto row = [&](const std::vector<std::string> &cells, ImU32 color) {
                float cx = from.x + pad;
                for (size_t i = 0; i < cells.size() && i < columns; ++i) {
                    draw->AddText(font, size, ImVec2(cx, cy), color, cells[i].c_str());
                    cx += widths[i];
                }
                cy += rowH;
            };
            row(gScoreboard.columns, IM_COL32(120, 200, 230, 255));
            for (size_t i = 0; i < gScoreboard.rows.size(); ++i) {
                if (i % 2 == 0) {
                    draw->AddRectFilled(ImVec2(from.x + pad * 0.5f, cy - 3.0f * scale), ImVec2(to.x - pad * 0.5f, cy + rowH - 5.0f * scale), IM_COL32(255, 255, 255, 12));
                }
                row(gScoreboard.rows[i], IM_COL32(235, 240, 245, 255));
            }
        }
    }
} // namespace AvatarMP::Features::ScriptUi
