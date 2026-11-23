#include <utils/safe_win32.h>

#include "baseline_save.h"

#include "project_path.h"
#include "trace.h"

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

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
        // savegames beside games/ (Ubisoft Game Launcher/games/AFOP/AvatarMP -> Ubisoft Game Launcher).
        const fs::path root = project.parent_path().parent_path().parent_path() / "savegames";
        char stamp[32];
        const std::time_t now = std::time(nullptr);
        std::tm local {};
        localtime_s(&local, &now);
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        int installed = 0, already = 0;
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
        Trace("baseline save: %d slot(s) installed, %d already the baseline (in %s)", installed, already, root.string().c_str());
    }
} // namespace AvatarMP::Core
