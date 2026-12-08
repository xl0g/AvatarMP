#include <utils/safe_win32.h>

#include "baseline_save.h"

#include <atomic>

#include <tlhelp32.h>

#include "project_path.h"
#include "trace.h"

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <chrono>
#include <thread>
#include <vector>

namespace AvatarMP::Core {
    namespace {
        namespace fs = std::filesystem;

        std::string ReadAll(const fs::path &file) {
            std::ifstream in(file, std::ios::binary);
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        }
    } // namespace

    namespace {
        // The folders the game's saves can be in (<root>/<account>/<4740|5093>/*.save). Slow (it
        // searches the user's folders): found once.
        std::vector<fs::path> FindSaveRoots() {
        std::error_code error;
        const fs::path project  = fs::path(gProjectPath);
        // savegames beside games/ (Ubisoft Game Launcher/games/AFOP/AvatarMP -> Ubisoft Game Launcher),
        // or Ubisoft Connect's own folder when the game is installed elsewhere (as the launcher does).
        std::vector<fs::path> roots;
        {
            char value[MAX_PATH] {};
            DWORD size = sizeof(value);
            if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Ubisoft\\Launcher", "InstallDir", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, value, &size) == ERROR_SUCCESS) {
                roots.push_back(fs::path(value) / "savegames");
            }
        }
        // Ubisoft Connect's running program (it runs beside the game): its folder.
        if (HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snapshot != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W entry {};
            entry.dwSize = sizeof(entry);
            for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
                if (_wcsicmp(entry.szExeFile, L"upc.exe") != 0 && _wcsicmp(entry.szExeFile, L"UbisoftConnect.exe") != 0) {
                    continue;
                }
                if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)) {
                    wchar_t image[MAX_PATH] {};
                    DWORD length = MAX_PATH;
                    if (QueryFullProcessImageNameW(process, 0, image, &length)) {
                        roots.push_back(fs::path(image).parent_path() / "savegames");
                    }
                    CloseHandle(process);
                }
            }
            CloseHandle(snapshot);
        }
        roots.push_back(project.parent_path().parent_path().parent_path() / "savegames");
        if (const char *programs = std::getenv("ProgramFiles(x86)")) {
            roots.push_back(fs::path(programs) / "Ubisoft" / "Ubisoft Game Launcher" / "savegames");
        }
        // A game that does not run through Ubisoft Connect (none running, no registry entry) keeps
        // its saves elsewhere, in the same <root>/<account>/<4740|5093>/*.save layout: looked for
        // in the user's usual folders and the game's.
        {
            std::vector<fs::path> bases {project.parent_path()};
            for (const char *variable : {"APPDATA", "LOCALAPPDATA", "PUBLIC", "PROGRAMDATA"}) {
                if (const char *value = std::getenv(variable)) {
                    bases.push_back(fs::path(value));
                }
            }
            if (const char *home = std::getenv("USERPROFILE")) {
                bases.push_back(fs::path(home) / "Documents");
                bases.push_back(fs::path(home) / "Saved Games");
            }
            for (const auto &base : bases) {
                fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, error), end;
                for (; !error && it != end; it.increment(error)) {
                    if (it.depth() > 6) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    const fs::path &file = it->path();
                    if (file.extension() != ".save") {
                        continue;
                    }
                    const std::string product = file.parent_path().filename().string();
                    if (product != "4740" && product != "5093") {
                        continue;
                    }
                    const fs::path root = file.parent_path().parent_path().parent_path();
                    if (std::find(roots.begin(), roots.end(), root) == roots.end()) {
                        roots.push_back(root);
                        Trace("baseline save: the game's saves found in %s", root.string().c_str());
                    }
                }
                error.clear();
            }
        }
        return roots;
        }

        // Every slot under the roots made the baseline; a slot that differs is kept in save-backups
        // first. Quiet: nothing traced unless a slot was installed. Returns the slots installed, or
        // -1 if `check` only (none changed) found some that differ.
        int InstallInto(const std::vector<fs::path> &roots, const std::string &wanted, bool quiet, bool check) {
        std::error_code error;
        const fs::path project  = fs::path(gProjectPath);
        const fs::path baseline = project / "baseline.save";
        char stamp[32];
        const std::time_t now = std::time(nullptr);
        std::tm local {};
        localtime_s(&local, &now);
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        int installed = 0, already = 0;
        for (const auto &root : roots)
        for (const auto &account : fs::directory_iterator(root, error)) {
            for (const char *product : {"4740", "5093"}) {
                const fs::path folder = account.path() / product;
                for (const auto &file : fs::directory_iterator(folder, error)) {
                    if (file.path().extension() != ".save") {
                        continue;
                    }
                    if (ReadAll(file.path()) == wanted) {
                        ++already;
                        continue;
                    }
                    if (check) {
                        Trace("baseline save: %s is NOT the baseline when the world starts (left as it is: replaced now, after the game read it, the load never ended)", file.path().string().c_str());
                        ++installed;
                        continue;
                    }
                    const fs::path backups = project / "save-backups";
                    fs::create_directories(backups, error);
                    const fs::path kept = backups / (file.path().stem().string() + "." + stamp + ".save");
                    fs::copy_file(file.path(), kept, fs::copy_options::overwrite_existing, error);
                    if (fs::copy_file(baseline, file.path(), fs::copy_options::overwrite_existing, error)) {
                        ++installed;
                        Trace("baseline save: installed in %s (the one there kept as %s)", file.path().string().c_str(), kept.string().c_str());
                    }
                    else {
                        Trace("baseline save: NOT installed in %s: %s", file.path().string().c_str(), error.message().c_str());
                    }
                }
            }
        }
        if (check) {
            return installed ? -1 : 0;
        }
        if (!quiet || installed) {
            Trace("baseline save: %d slot(s) installed, %d already the baseline (in %s)", installed, already, roots.empty() ? "?" : roots.front().string().c_str());
        }
        if (!quiet && !installed && !already) {
            for (const auto &root : roots) {
                Trace("baseline save: looked in %s", root.string().c_str());
            }
        }
        return installed;
        }

        std::vector<fs::path> gRoots;
        std::string gWanted;
        std::atomic_bool gSettled {false};
        std::atomic_int gSyncs {0};
        std::atomic_bool gWatchStopped {false};
    } // namespace

    void InstallBaselineSave() {
        const fs::path baseline = fs::path(gProjectPath) / "baseline.save";
        gWanted                 = ReadAll(baseline);
        if (gWanted.empty()) {
            Trace("baseline save: no %s", baseline.string().c_str());
            gSettled = true;
            return;
        }
        gRoots = FindSaveRoots();
        InstallInto(gRoots, gWanted, false, false);
        // Ubisoft Connect's save sync writes the cloud copy over a slot some seconds into the game's
        // start (6 s on 2026-11-23): put back at once, for a minute, before the game reads its
        // profiles. Replaced after that read, the load stopped in persistence state 11 forever.
        std::thread([roots = gRoots, wanted = gWanted]() {
            for (int i = 0; i < 120; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (gWatchStopped) {
                    if (!gSettled) {
                        gSettled = true;
                    }
                    Trace("baseline save: no longer watched (the game read its profiles, %.1f s into the start)", (i + 1) * 0.5);
                    return;
                }
                if (const int installed = InstallInto(roots, wanted, true, false); installed > 0) {
                    ++gSyncs;
                    Trace("baseline save: a slot was written over %.1f s into the start (the save sync): put back", (i + 1) * 0.5);
                    if (!gSettled) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));
                        gSettled = true;
                        Trace("baseline save: settled after the save sync");
                    }
                }
                if (!gSettled && i + 1 >= 30) {
                    gSettled = true;
                    Trace("baseline save: settled, no save sync in 15 s");
                }
            }
        }).detach();
    }

    void StopBaselineWatch() {
        gWatchStopped = true;
    }

    int BaselineSaveSyncs() {
        return gSyncs;
    }

    bool BaselineSaveSettled() {
        return gSettled;
    }

    bool BaselineSaveInPlace() {
        if (gWanted.empty()) {
            return true;
        }
        return InstallInto(gRoots, gWanted, true, true) == 0;
    }
} // namespace AvatarMP::Core
