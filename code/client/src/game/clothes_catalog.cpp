#include <utils/safe_win32.h>

#include "clothes_catalog.h"
#include "player_clone.h"
#include "local_player.h"

#include "core/project_path.h"
#include "core/trace.h"
#include "sdk/call.h"
#include "sdk/guard.h"
#include "sdk/look_graph.h"
#include "sdk/patterns.h"
#include "sdk/shared_data.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        using json = nlohmann::json;

        // Configs whose look graph is not a human's outfit, though their metrics say human
        // (docs/re/human_clothes_catalog.md 2.1).
        constexpr const char *kNotHumans[] {"ampsuit", "samson", "scorpion", "dragon", "turret", "wyvern", "hellhound", "camera", "cart", "hornet", "helicopter", "sentry", "targetdummy"};
        constexpr const char *kCriteriaNames[5][8] {
            {"ethcau", "ethsas", "ethafa", "ethhis", "etheas", "ethmie"},
            {"headna", "headha", "headch"},
            {"handna", "handch"},
            {"persta", "perbra", "perdef", "perfea", "perhun"},
            {"npcsta", "npclig"},
        };
        constexpr uint32_t kMaxNodes = 20000, kMaxVariants = 2000, kMaxGraphs = 20000;

        struct Root {
            std::string path, rig;
            std::vector<std::string> configs;
        };

        struct Variant {
            std::string path;
            SDK::Guid uid {};
            float weight = 0.0f;
            uint8_t masks[5] {};
        };
        struct Slot {
            int32_t id         = 0;
            uint8_t type       = 0;
            float probability  = 0.0f;
            bool useCriteria   = false;
            bool hasEntries    = false;
            std::vector<Variant> variants;
        };
        struct Graph {
            bool parsed  = false;
            bool root    = false; // a type-1 node: the body (key +root)
            bool content = false; // a type-2 node: drawable content
            std::vector<Slot> slots;
        };

        struct Walk {
            bool running = false, done = false;
            std::vector<Root> roots;
            size_t next = 0;
            std::map<std::string, Graph> graphs;
            std::map<std::string, std::vector<std::string>> reached; // root -> graphs it reaches
            size_t failed = 0;
            double ms     = 0.0;
            std::string result;
        };
        std::mutex gMutex;
        Walk gWalk;
        std::string gOutfitsJson;        // HumanOutfitsJson, from the last walk
        std::vector<std::string> gParts; // CatalogParts
        ULONGLONG gAutoTriedAt = 0;      // the first walk, started once the configs are there

        // "blue/graph objects/gear/cus_13_gear.mgraphobject" -> "cus_13_gear".
        std::string ShortPart(const std::string &path) {
            const size_t slash = path.find_last_of('/');
            std::string name   = slash == std::string::npos ? path : path.substr(slash + 1);
            const size_t dot   = name.find('.');
            return dot == std::string::npos ? name : name.substr(0, dot);
        }
        // Skin tones as the creator names them, by ethnicity criterion bit (kCriteriaNames[0]).
        constexpr const char *kTones[] {"cau", "sas", "afr", "his", "eas", "mid"};

        // gMutex held: the creator's view of a finished walk.
        void BuildCreatorData(Walk &walk) {
            json outfits = json::array();
            std::set<std::string> parts;
            for (const Root &root : walk.roots) {
                const auto graph = walk.graphs.find(root.path);
                if (!root.rig.empty() || graph == walk.graphs.end() || root.configs.empty()) {
                    continue; // a rig of its own (the AMP suit pilot): not our human's body
                }
                json slots = json::array();
                for (const Slot &slot : graph->second.slots) {
                    json variants = json::array();
                    for (const Variant &v : slot.variants) {
                        const std::string part = v.path.empty() ? std::string() : ShortPart(v.path);
                        if (part.empty() || part.find("weapon_codex") != std::string::npos) {
                            continue; // a weapon prop, or a variant without a graph of its own
                        }
                        json tones = json::array();
                        for (int t = 0; t < 6; ++t) {
                            if (v.masks[0] & (1u << t)) {
                                tones.push_back(kTones[t]);
                            }
                        }
                        variants.push_back({{"part", part}, {"eth", std::move(tones)}});
                        if (part.rfind("human_character", 0) != 0) {
                            parts.insert(part);
                        }
                    }
                    if (!variants.empty()) {
                        slots.push_back({{"p", slot.probability}, {"opt", slot.hasEntries}, {"v", std::move(variants)}});
                    }
                }
                if (!slots.empty()) {
                    outfits.push_back({{"name", root.configs.front()}, {"configs", root.configs}, {"slots", std::move(slots)}});
                }
            }
            gOutfitsJson = json {{"outfits", std::move(outfits)}}.dump();
            gParts.assign(parts.begin(), parts.end());
        }

        template <size_t N>
        void CopyText(char (&to)[N], const char *from) {
            to[0] = 0;
            if (from) {
                strncpy_s(to, from, _TRUNCATE);
            }
        }

        SDK::C_SharedData *SharedData() {
            SDK::C_SharedData *shared = nullptr;
            for (const uintptr_t slot : {SDK::Addresses().ServerRealm, SDK::Addresses().ClientRealm}) {
                if (slot && !shared) {
                    SDK::Try([&] { shared = *reinterpret_cast<SDK::C_SharedData *const *>(slot); });
                }
            }
            return shared;
        }

        std::vector<Root> HumanRoots(size_t *configs) {
            std::map<std::string, Root> byPath;
            *configs                     = 0;
            SDK::C_SharedData *shared    = SharedData();
            SDK::C_NpcConfigDatabase *db = nullptr;
            uint32_t count               = 0;
            if (!shared || !SDK::Try([&] {
                    db    = shared->GetNpcConfigs();
                    count = db ? db->GetCount() : 0;
                })) {
                return {};
            }
            for (uint32_t i = 0; i < std::min(count, 20000u); ++i) {
                char name[160] {}, rig[160] {}, graph[260] {}, metrics[64] {};
                bool fixed = false;
                if (!SDK::Try([&] {
                        const SDK::C_NpcConfig *config = db->GetItem(i).pConfig;
                        if (!config) {
                            return;
                        }
                        CopyText(name, config->GetName());
                        CopyText(rig, config->GetRig());
                        CopyText(graph, config->GetLookGraph());
                        CopyText(metrics, config->GetMetrics());
                        fixed = config->HasFixedVisual();
                    })) {
                    continue;
                }
                ++*configs;
                if (!name[0] || !graph[0] || fixed || std::strcmp(metrics, "metrics_human") != 0) {
                    continue;
                }
                if (std::any_of(std::begin(kNotHumans), std::end(kNotHumans), [&](const char *word) { return std::strstr(name, word) != nullptr; })) {
                    continue;
                }
                Root &root = byPath[graph];
                root.path  = graph;
                if (root.rig.empty()) {
                    root.rig = rig;
                }
                root.configs.emplace_back(name);
            }
            std::vector<Root> roots;
            for (auto &[path, root] : byPath) {
                roots.push_back(std::move(root));
            }
            return roots;
        }

        // One root through the game's tree loader: every graph it reaches, walked.
        bool WalkRoot(const Root &root, std::vector<std::pair<std::string, Graph>> &out) {
            const auto &a = SDK::Addresses();
            if (!a.LookTree_Init || !a.LookTree_Load || !a.LookTree_Destroy) {
                return false;
            }
            auto tree = std::make_unique<SDK::C_LookTree>();
            std::memset(tree.get(), 0, sizeof(SDK::C_LookTree));
            const uintptr_t at = SDK::AddressOf(tree.get());
            if (!SDK::Try([&] { SDK::Call<void(uintptr_t)>(a.LookTree_Init, at); })) {
                return false;
            }
            const bool loaded = SDK::Try([&] { SDK::Call<void(uintptr_t, const char *)>(a.LookTree_Load, at, root.path.c_str()); });
            uint32_t count    = 0;
            if (loaded) {
                SDK::Try([&] { count = std::min(tree->GetGraphCount(), kMaxGraphs); });
            }
            for (uint32_t g = 0; g < count; ++g) {
                char path[260] {};
                const SDK::C_LookGraph *graph = nullptr;
                uint32_t nodes                = 0;
                if (!SDK::Try([&] {
                        const SDK::S_LookGraphEntry &entry = tree->GetGraph(g);
                        CopyText(path, entry.path.Data());
                        graph = entry.pGraph;
                        nodes = graph ? std::min(graph->GetNodeCount(), kMaxNodes) : 0;
                    }) ||
                    !path[0]) {
                    continue;
                }
                Graph walked;
                walked.parsed = graph != nullptr;
                for (uint32_t n = 0; n < nodes; ++n) {
                    Slot slot;
                    uint32_t variants = 0;
                    if (!SDK::Try([&] {
                            const SDK::C_LookNode &node = graph->GetNode(n);
                            slot.id                     = node.GetId();
                            slot.type                   = node.GetType();
                            slot.probability            = node.GetProbability();
                            slot.useCriteria            = node.UsesCriteria();
                            slot.hasEntries             = node.HasEntries();
                            variants                    = (slot.type == SDK::C_LookNode::Slot || slot.type == SDK::C_LookNode::Choice) ? std::min(node.GetVariantCount(), kMaxVariants) : 0;
                        })) {
                        continue;
                    }
                    walked.root |= slot.type == SDK::C_LookNode::Root;
                    walked.content |= slot.type == SDK::C_LookNode::Content;
                    if (slot.type != SDK::C_LookNode::Slot && slot.type != SDK::C_LookNode::Choice) {
                        continue;
                    }
                    for (uint32_t v = 0; v < variants; ++v) {
                        Variant variant;
                        char file[260] {};
                        if (!SDK::Try([&] {
                                const SDK::S_LookVariant &item = graph->GetNode(n).GetVariant(v);
                                CopyText(file, item.path.Data());
                                variant.uid    = item.uid;
                                variant.weight = item.weight;
                                std::memcpy(variant.masks, item.masks, sizeof(variant.masks));
                            })) {
                            continue;
                        }
                        variant.path = file;
                        slot.variants.push_back(std::move(variant));
                    }
                    walked.slots.push_back(std::move(slot));
                }
                out.emplace_back(path, std::move(walked));
            }
            SDK::Try([&] { SDK::Call<void(uintptr_t)>(a.LookTree_Destroy, at); });
            return loaded;
        }

        json MasksJson(const uint8_t (&masks)[5]) {
            json out = json::object();
            constexpr const char *kGroups[5] {"ethnicity", "head", "hand", "persona", "class"};
            for (int c = 0; c < 5; ++c) {
                json names = json::array();
                for (int bit = 0; bit < 8 && kCriteriaNames[c][bit]; ++bit) {
                    if (masks[c] & (1u << bit)) {
                        names.push_back(kCriteriaNames[c][bit]);
                    }
                }
                out[kGroups[c]] = names;
            }
            return out;
        }

        std::string GuidText(const SDK::Guid &g) {
            char text[40];
            std::snprintf(text, sizeof(text), "%016llX%016llX", static_cast<unsigned long long>(g.high), static_cast<unsigned long long>(g.low));
            return text;
        }

        // Called with gMutex held.
        void Finish(Walk &walk) {
            json roots = json::array();
            for (const Root &root : walk.roots) {
                roots.push_back({{"path", root.path}, {"rig", root.rig}, {"configs", root.configs}, {"graphs", walk.reached[root.path]}});
            }
            json graphs = json::object();
            size_t parts = 0, slots = 0;
            for (const auto &[path, graph] : walk.graphs) {
                json slotList = json::array();
                json options  = json::array();
                for (const Slot &slot : graph.slots) {
                    json variants = json::array();
                    for (const Variant &v : slot.variants) {
                        json item = {{"weight", v.weight}, {"criteria", MasksJson(v.masks)}};
                        if (!v.path.empty()) {
                            item["path"] = v.path;
                        }
                        else {
                            item["uid"] = GuidText(v.uid);
                        }
                        variants.push_back(std::move(item));
                    }
                    slotList.push_back({{"node", slot.id}, {"type", slot.type}, {"probability", slot.probability}, {"useCriteria", slot.useCriteria}, {"option", slot.hasEntries}, {"variants", std::move(variants)}});
                    if (slot.type == SDK::C_LookNode::Slot && slot.hasEntries) {
                        options.push_back(slot.id);
                    }
                    ++slots;
                }
                const bool part = graph.root || graph.content;
                parts += part ? 1 : 0;
                // The key the look list (agent+0xAE8) takes: path [+root] [+o<node>...] +d.
                graphs[path] = {{"parsed", graph.parsed}, {"root", graph.root}, {"content", graph.content}, {"key", path + (graph.root ? "+root" : "") + "+d"}, {"options", std::move(options)},
                    {"slots", std::move(slotList)}};
            }
            const json doc = {{"source", "docs/re/human_clothes_catalog.md 2"}, {"roots", std::move(roots)}, {"graphs", std::move(graphs)}};
            const std::string file = Core::gProjectPath + "\\human_catalog.json";
            std::ofstream out(file, std::ios::binary);
            out << doc.dump(1);
            char line[256];
            std::snprintf(line, sizeof(line), "%zu roots, %zu graphs (%zu drawable parts), %zu slots, %zu roots failed, %.0f ms: %s", walk.roots.size(), walk.graphs.size(), parts, slots, walk.failed, walk.ms,
                out ? "AvatarMP\\human_catalog.json" : "the file could not be written");
            walk.result  = line;
            walk.running = false;
            walk.done    = true;
            BuildCreatorData(walk);
            Core::Trace("clothes: %s", line);
        }
    } // namespace

    namespace {
        // gMutex held.
        std::string StartLocked() {
        if (gWalk.running) {
            return "already walking (clothes status)";
        }
        size_t configs  = 0;
        auto roots      = HumanRoots(&configs);
        if (roots.empty()) {
            return "no human NPC config found (" + std::to_string(configs) + " configs read; is the world loaded?)";
        }
        gWalk         = Walk {};
        gWalk.roots   = std::move(roots);
        gWalk.running = true;
        Core::Trace("clothes: %zu human look graphs from %zu configs, one per frame", gWalk.roots.size(), configs);
        return std::to_string(gWalk.roots.size()) + " human look graphs (of " + std::to_string(configs) + " configs), walked one per frame";
        }
    } // namespace

    std::string StartClothesCatalog() {
        std::lock_guard lock(gMutex);
        return StartLocked();
    }

    std::string HumanOutfitsJson() {
        std::lock_guard lock(gMutex);
        return gOutfitsJson;
    }

    std::vector<std::string> CatalogParts() {
        std::lock_guard lock(gMutex);
        return gParts;
    }

    std::vector<std::string> OutfitPartsFor(const std::string &piece, const std::string &tone) {
        std::lock_guard lock(gMutex);
        if (!gWalk.done) {
            return {};
        }
        int toneBit = -1;
        for (int t = 0; t < 6; ++t) {
            toneBit = tone == kTones[t] ? t : toneBit;
        }
        const auto female = [](const std::string &n) { return n.size() > 2 && (n.compare(n.size() - 2, 2, "_f") == 0 || n.find("_f_") != std::string::npos); };
        // The outfit with the fewest slots that draws the piece: the named character's own, not a
        // crowd outfit that lists it among others.
        const Graph *best = nullptr;
        for (const Root &root : gWalk.roots) {
            const auto graph = gWalk.graphs.find(root.path);
            if (!root.rig.empty() || graph == gWalk.graphs.end()) {
                continue;
            }
            bool draws = false;
            for (const Slot &slot : graph->second.slots) {
                for (const Variant &v : slot.variants) {
                    draws = draws || (!v.path.empty() && ShortPart(v.path) == piece);
                }
            }
            if (draws && (!best || graph->second.slots.size() < best->slots.size())) {
                best = &graph->second;
            }
        }
        std::vector<std::string> parts;
        if (!best) {
            return parts;
        }
        for (const Slot &slot : best->slots) {
            if (slot.probability < 50.0f) {
                continue; // worn by some of them only
            }
            const Variant *pick = nullptr;
            int score           = -1;
            for (const Variant &v : slot.variants) {
                const std::string part = v.path.empty() ? std::string() : ShortPart(v.path);
                if (part.empty() || part.find("weapon_codex") != std::string::npos || part.find("flashlight") != std::string::npos) {
                    continue;
                }
                // The piece itself first, then a male variant of our tone, then any male, then any.
                const int s = (part == piece ? 8 : 0) + (!female(part) ? 4 : 0) + (toneBit >= 0 && (v.masks[0] & (1u << toneBit)) ? 2 : 0) + 1;
                if (s > score) {
                    score = s;
                    pick  = &v;
                }
            }
            if (pick) {
                const std::string part = ShortPart(pick->path);
                if (std::find(parts.begin(), parts.end(), part) == parts.end()) {
                    parts.push_back(part);
                }
            }
        }
        return parts;
    }

    std::string ClothesCatalogStatus() {
        std::lock_guard lock(gMutex);
        if (gWalk.running) {
            return "walking: " + std::to_string(gWalk.next) + " of " + std::to_string(gWalk.roots.size()) + " roots, " + std::to_string(gWalk.graphs.size()) + " graphs so far";
        }
        return gWalk.done ? gWalk.result : "not walked yet (clothes start)";
    }

    void ClothesCatalogFrame() {
        std::lock_guard lock(gMutex);
        if (!gWalk.running && !gWalk.done) {
            // The first walk by itself once the NPC configs are loaded (the creator's outfit list).
            const ULONGLONG now = GetTickCount64();
            // In the world only: the configs are there during the load already, and trees walked then
            // faulted in the game's loader (caught, those roots lost, 2026-12-18).
            LocalPlayerState local;
            if (now - gAutoTriedAt >= 3000 && IsLocalInWorld() && ReadLocalPlayer(local) && local.entity) {
                gAutoTriedAt = now;
                size_t configs = 0;
                if (!HumanRoots(&configs).empty()) {
                    Core::Trace("clothes: first walk by itself: %s", StartLocked().c_str());
                }
            }
            return;
        }
        if (!gWalk.running) {
            return;
        }
        if (gWalk.next >= gWalk.roots.size()) {
            Finish(gWalk);
            return;
        }
        const Root &root = gWalk.roots[gWalk.next++];
        const auto start = std::chrono::steady_clock::now();
        std::vector<std::pair<std::string, Graph>> found;
        const bool ok   = WalkRoot(root, found);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        gWalk.ms += ms;
        gWalk.failed += ok ? 0 : 1;
        auto &reached = gWalk.reached[root.path];
        for (auto &[path, graph] : found) {
            reached.push_back(path);
            gWalk.graphs.try_emplace(path, std::move(graph));
        }
        if (!ok || gWalk.next <= 3 || ms > 200.0) {
            Core::Trace("clothes: %zu/%zu %s: %zu graphs, %.1f ms%s", gWalk.next, gWalk.roots.size(), root.path.c_str(), found.size(), ms, ok ? "" : " (FAILED)");
        }
    }
} // namespace AvatarMP::Game
