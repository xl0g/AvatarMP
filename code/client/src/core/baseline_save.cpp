#include <utils/safe_win32.h>

#include "baseline_save.h"

#include "project_path.h"
#include "trace.h"

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstdlib>
#include <string>
#include <vector>

namespace AvatarMP::Core {
    namespace {
        namespace fs = std::filesystem;

        std::string ReadAll(const fs::path &file) {
            std::ifstream in(file, std::ios::binary);
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        }
    } // namespace

    void InstallBaselineSave() {
        std::error_code error;
        const fs::path project  = fs::path(gProjectPath);
        const fs::path baseline = project / "baseline.save";
        const std::string wanted = ReadAll(baseline);
        if (wanted.empty()) {
            Trace("baseline save: no %s", baseline.string().c_str());
            return;
        }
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
        roots.push_back(project.parent_path().parent_path().parent_path() / "savegames");
        if (const char *programs = std::getenv("ProgramFiles(x86)")) {
            roots.push_back(fs::path(programs) / "Ubisoft" / "Ubisoft Game Launcher" / "savegames");
        }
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
        Trace("baseline save: %d slot(s) installed, %d already the baseline (in %s)", installed, already, roots.front().string().c_str());
        if (!installed && !already) {
            for (const auto &root : roots) {
                Trace("baseline save: looked in %s", root.string().c_str());
            }
        }
    }
} // namespace AvatarMP::Core
