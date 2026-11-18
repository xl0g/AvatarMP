// AvatarMP launcher: brings a tester's game folder up to date with the published build, updates
// itself, writes the server to connect to, then starts the game through Ubisoft Connect.
//
// The update server holds (scripts/publish_beta.sh):
//   manifest.txt      "version <text>", "server <host> <port>", "launcher <sha256> <size>",
//                     "note <text>" lines (what changed), then "file <sha256> <size> <path>" per
//                     file, paths relative to the game folder (where afop.exe is)
//   files/<sha256>    each file's content, named by its hash: never changes once written
// Files whose hash already matches are left alone; the others are downloaded, checked and put in
// place. When the published launcher differs from this one, it replaces itself and restarts: testers
// keep the first AvatarMPLauncher.exe they were given. launcher.ini beside the launcher may set url=
// (the update server) and game= (the game folder).
//
// --snapshot <file.bmp> draws the window with sample content into a picture and exits (no network).

#include <windows.h>

#include <bcrypt.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <winhttp.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
    constexpr const wchar_t *kUbisoftGameId = L"4740"; // Avatar: Frontiers of Pandora in Ubisoft Connect

    // ------------------------------------------------------------------------------------------
    // Text, settings, files
    // ------------------------------------------------------------------------------------------

    std::wstring Wide(const std::string &text) {
        if (text.empty()) {
            return {};
        }
        const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
        std::wstring out(size, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
        return out;
    }

    std::string Narrow(const std::wstring &text) {
        if (text.empty()) {
            return {};
        }
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
        std::string out(size, '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
        return out;
    }

    fs::path ExePath() {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        return fs::path(path);
    }

    std::map<std::string, std::string> ReadSettings(const fs::path &file) {
        std::map<std::string, std::string> settings;
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const auto equals = line.find('=');
            if (equals != std::string::npos && line[0] != '#') {
                settings[line.substr(0, equals)] = line.substr(equals + 1);
            }
        }
        return settings;
    }

    void WriteSettings(const fs::path &file, const std::map<std::string, std::string> &settings) {
        std::ofstream out(file, std::ios::trunc);
        for (const auto &[key, value] : settings) {
            out << key << '=' << value << '\n';
        }
    }

    fs::path GameFolderFromUbisoft() {
        const std::wstring key = std::wstring(L"SOFTWARE\\Ubisoft\\Launcher\\Installs\\") + kUbisoftGameId;
        wchar_t value[MAX_PATH] {};
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"InstallDir", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, value, &size) == ERROR_SUCCESS) {
            return fs::path(value);
        }
        return {};
    }

    bool HasGame(const fs::path &folder) {
        std::error_code error;
        return !folder.empty() && fs::exists(folder / L"afop.exe", error);
    }

    // GET over HTTP(S). With a file, the body is written there (progress reported), else returned.
    bool Download(const std::string &url, std::string *body, const fs::path *file, const std::function<void(uint64_t)> &progress) {
        const std::wstring wide = Wide(url);
        URL_COMPONENTS parts {};
        parts.dwStructSize     = sizeof(parts);
        wchar_t host[256] {}, path[2048] {};
        parts.lpszHostName     = host;
        parts.dwHostNameLength = 256;
        parts.lpszUrlPath      = path;
        parts.dwUrlPathLength  = 2048;
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) {
            return false;
        }
        HINTERNET session    = WinHttpOpen(L"AvatarMPLauncher/2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        HINTERNET connection = session ? WinHttpConnect(session, host, parts.nPort, 0) : nullptr;
        HINTERNET request    = connection ? WinHttpOpenRequest(connection, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
        bool ok              = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr);
        if (ok) {
            DWORD status = 0, size = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
            ok = status == 200;
        }
        std::ofstream out;
        if (ok && file) {
            out.open(*file, std::ios::binary | std::ios::trunc);
            ok = out.good();
        }
        std::vector<char> buffer(1 << 16);
        while (ok) {
            DWORD read = 0;
            if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
                ok = false;
                break;
            }
            if (read == 0) {
                break;
            }
            if (file) {
                out.write(buffer.data(), read);
                if (progress) {
                    progress(read);
                }
            }
            else {
                body->append(buffer.data(), read);
            }
        }
        for (HINTERNET handle : {request, connection, session}) {
            if (handle) {
                WinHttpCloseHandle(handle);
            }
        }
        return ok;
    }

    std::string Sha256(const fs::path &file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return {};
        }
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash     = nullptr;
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 || BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
            return {};
        }
        std::vector<char> buffer(1 << 20);
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            if (in.gcount() > 0) {
                BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(in.gcount()), 0);
            }
        }
        unsigned char digest[32];
        BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        char hex[65];
        for (int i = 0; i < 32; ++i) {
            std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
        }
        return std::string(hex, 64);
    }

    struct Entry {
        std::string sha;
        uint64_t size = 0;
        std::string path;
    };

    struct Manifest {
        std::string version;
        std::string host;
        int port = 0;
        Entry launcher;
        std::vector<std::string> notes;
        std::vector<Entry> files;
    };

    Manifest Parse(const std::string &text) {
        Manifest manifest;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            std::istringstream words(line);
            std::string kind;
            words >> kind;
            if (kind == "version") {
                std::getline(words >> std::ws, manifest.version);
            }
            else if (kind == "server") {
                words >> manifest.host >> manifest.port;
            }
            else if (kind == "launcher") {
                words >> manifest.launcher.sha >> manifest.launcher.size;
            }
            else if (kind == "note") {
                std::string note;
                std::getline(words >> std::ws, note);
                manifest.notes.push_back(note);
            }
            else if (kind == "file") {
                Entry entry;
                words >> entry.sha >> entry.size;
                std::getline(words >> std::ws, entry.path);
                // Only plain relative paths inside the game folder.
                if (entry.sha.size() == 64 && !entry.path.empty() && entry.path.find("..") == std::string::npos && entry.path[0] != '/' && entry.path[0] != '\\' && entry.path.find(':') == std::string::npos) {
                    manifest.files.push_back(entry);
                }
            }
        }
        return manifest;
    }

    std::wstring Megabytes(uint64_t bytes) {
        wchar_t text[32];
        swprintf(text, 32, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return text;
    }

    // ------------------------------------------------------------------------------------------
    // State shared by the update thread and the window
    // ------------------------------------------------------------------------------------------

    enum class Phase { Checking, Updating, Ready, Failed, NoGame };

    struct State {
        std::mutex mutex;
        Phase phase = Phase::Checking;
        std::wstring status = L"Checking for updates...";
        std::wstring version;
        std::wstring server;
        std::vector<std::wstring> notes;
        double progress = 0.0; // 0..1
    };
    State gState;
    HWND gWindow = nullptr;
    constexpr UINT kRefresh   = WM_APP + 1;
    constexpr UINT kRestart   = WM_APP + 2;

    fs::path gGame;
    fs::path gIni;
    std::map<std::string, std::string> gSettings;
    std::string gBase;
    Manifest gManifest;
    std::wstring gNewLauncher; // set when the launcher replaced itself

    // launcher.log beside the launcher: what it did, for support.
    void Log(const std::wstring &line) {
        static std::mutex mutex;
        std::lock_guard lock(mutex);
        std::ofstream out(ExePath().parent_path() / L"launcher.log", std::ios::app);
        SYSTEMTIME now;
        GetLocalTime(&now);
        char stamp[32];
        std::snprintf(stamp, sizeof(stamp), "[%02u:%02u:%02u] ", now.wHour, now.wMinute, now.wSecond);
        out << stamp << Narrow(line) << '\n';
    }

    void Set(Phase phase, const std::wstring &status, double progress = -1.0) {
        {
            std::lock_guard lock(gState.mutex);
            if (gState.status != status && phase != Phase::Updating) {
                Log(status);
            }
        }
        {
            std::lock_guard lock(gState.mutex);
            gState.phase  = phase;
            gState.status = status;
            if (progress >= 0.0) {
                gState.progress = progress;
            }
        }
        if (gWindow) {
            PostMessageW(gWindow, kRefresh, 0, 0);
        }
    }

    // ------------------------------------------------------------------------------------------
    // Updating
    // ------------------------------------------------------------------------------------------

    // The launcher replaces itself: Windows lets a running exe be renamed, not overwritten.
    bool UpdateLauncher() {
        const Entry &published = gManifest.launcher;
        if (published.sha.size() != 64 || Sha256(ExePath()) == published.sha) {
            return false;
        }
        Set(Phase::Updating, L"Updating the launcher...", 0.0);
        const fs::path self      = ExePath();
        const fs::path fresh     = fs::path(self.wstring() + L".new");
        const fs::path previous  = fs::path(self.wstring() + L".old");
        std::error_code error;
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
            ok = Download(gBase + "/files/" + published.sha, nullptr, &fresh, nullptr) && Sha256(fresh) == published.sha;
        }
        if (!ok) {
            fs::remove(fresh, error);
            return false; // keep going with this one
        }
        fs::remove(previous, error);
        if (!MoveFileExW(self.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(fresh, error);
            return false;
        }
        if (!MoveFileExW(fresh.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(previous.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);
            return false;
        }
        gNewLauncher = self.wstring();
        Log(L"launcher updated to " + Wide(published.sha.substr(0, 12)) + L", restarting");
        if (gWindow) {
            PostMessageW(gWindow, kRestart, 0, 0);
        }
        return true;
    }

    void UpdateThread() {
        std::string text;
        // The time in the query keeps any cache from handing out an old manifest.
        if (!Download(gBase + "/manifest.txt?t=" + std::to_string(GetTickCount64()), &text, nullptr, nullptr)) {
            Set(Phase::Failed, L"Cannot reach the update server. Check your connection and try again.");
            return;
        }
        gManifest = Parse(text);
        if (gManifest.files.empty()) {
            Set(Phase::Failed, L"The published build is empty or unreadable.");
            return;
        }
        {
            std::lock_guard lock(gState.mutex);
            gState.version = Wide(gManifest.version);
            gState.server  = gManifest.host.empty() ? L"" : Wide(gManifest.host) + L":" + std::to_wstring(gManifest.port);
            gState.notes.clear();
            for (const auto &note : gManifest.notes) {
                gState.notes.push_back(Wide(note));
            }
        }
        if (UpdateLauncher()) {
            return; // restarting
        }
        if (!HasGame(gGame)) {
            Set(Phase::NoGame, L"Avatar: Frontiers of Pandora was not found. Choose its folder (the one with afop.exe).");
            return;
        }

        Set(Phase::Checking, L"Checking your files...", 0.0);
        std::vector<const Entry *> needed;
        uint64_t total = 0;
        for (size_t i = 0; i < gManifest.files.size(); ++i) {
            const Entry &entry     = gManifest.files[i];
            const fs::path target  = gGame / fs::path(Wide(entry.path));
            std::error_code error;
            if (!(fs::exists(target, error) && fs::file_size(target, error) == entry.size && Sha256(target) == entry.sha)) {
                needed.push_back(&entry);
                total += entry.size;
            }
            Set(Phase::Checking, L"Checking your files...", static_cast<double>(i + 1) / static_cast<double>(gManifest.files.size()));
        }

        uint64_t done = 0;
        for (size_t i = 0; i < needed.size(); ++i) {
            const Entry *entry       = needed[i];
            const fs::path target    = gGame / fs::path(Wide(entry->path));
            const fs::path temporary = fs::path(target.wstring() + L".download");
            std::error_code error;
            fs::create_directories(target.parent_path(), error);
            const std::wstring label = L"Downloading " + std::to_wstring(i + 1) + L"/" + std::to_wstring(needed.size()) + L"  " + fs::path(Wide(entry->path)).filename().wstring() + L"  (" +
                                       Megabytes(done) + L" / " + Megabytes(total) + L")";
            Set(Phase::Updating, label, total ? static_cast<double>(done) / static_cast<double>(total) : 0.0);
            bool ok = false;
            for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
                uint64_t received = 0;
                ok = Download(gBase + "/files/" + entry->sha, nullptr, &temporary, [&](uint64_t bytes) {
                    received += bytes;
                    std::lock_guard lock(gState.mutex);
                    gState.progress = total ? static_cast<double>(done + received) / static_cast<double>(total) : 0.0;
                    PostMessageW(gWindow, kRefresh, 0, 0);
                }) && Sha256(temporary) == entry->sha;
            }
            if (!ok) {
                fs::remove(temporary, error);
                Set(Phase::Failed, L"Download failed for " + Wide(entry->path) + L". Try again.");
                return;
            }
            // A file in use (the game still running) cannot be replaced.
            if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                fs::remove(temporary, error);
                Set(Phase::Failed, L"Cannot replace " + Wide(entry->path) + L": close the game, then try again.");
                return;
            }
            done += entry->size;
            Log(L"updated " + Wide(entry->path));
        }

        // The server to connect to, read by the mod for its connect window.
        if (!gManifest.host.empty()) {
            std::error_code error;
            fs::create_directories(gGame / L"AvatarMP", error);
            std::ofstream out(gGame / L"AvatarMP" / L"server.txt", std::ios::trunc);
            out << gManifest.host << ' ' << gManifest.port << '\n';
        }
        Set(Phase::Ready, needed.empty() ? L"Up to date. Ready to play." : L"Updated. Ready to play.", 1.0);
    }

    // ------------------------------------------------------------------------------------------
    // Window (drawn by hand: dark, one accent colour)
    // ------------------------------------------------------------------------------------------

    constexpr int kWidth = 780, kHeight = 480;
    const COLORREF kBackground = RGB(14, 20, 26), kPanel = RGB(22, 31, 39), kText = RGB(226, 234, 238), kDim = RGB(132, 150, 160);
    const COLORREF kAccent = RGB(46, 160, 200), kAccentDark = RGB(28, 112, 146), kGood = RGB(80, 210, 120), kBad = RGB(224, 92, 80);

    HFONT gTitleFont, gTextFont, gSmallFont, gButtonFont;
    RECT gPlayButton {kWidth - 250, kHeight - 92, kWidth - 30, kHeight - 36};
    RECT gFolderLink {30, kHeight - 30, 300, kHeight - 10};
    bool gHoverPlay = false;

    HFONT Font(int size, int weight) {
        return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    }

    void Fill(HDC dc, const RECT &rect, COLORREF colour) {
        HBRUSH brush = CreateSolidBrush(colour);
        FillRect(dc, &rect, brush);
        DeleteObject(brush);
    }

    void RoundFill(HDC dc, const RECT &rect, COLORREF colour, int radius) {
        HBRUSH brush = CreateSolidBrush(colour);
        HPEN pen     = CreatePen(PS_SOLID, 1, colour);
        HGDIOBJ oldBrush = SelectObject(dc, brush), oldPen = SelectObject(dc, pen);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
    }

    void Text(HDC dc, const std::wstring &text, RECT rect, HFONT font, COLORREF colour, UINT format) {
        SelectObject(dc, font);
        SetTextColor(dc, colour);
        DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, format);
    }

    bool PlayEnabled() {
        std::lock_guard lock(gState.mutex);
        return gState.phase == Phase::Ready || gState.phase == Phase::Failed || gState.phase == Phase::NoGame;
    }

    void Paint(HDC target) {
        // Drawn off-screen first: no flicker.
        HDC dc          = CreateCompatibleDC(target);
        HBITMAP bitmap  = CreateCompatibleBitmap(target, kWidth, kHeight);
        HGDIOBJ old     = SelectObject(dc, bitmap);
        SetBkMode(dc, TRANSPARENT);

        Phase phase;
        std::wstring status, version, server;
        std::vector<std::wstring> notes;
        double progress;
        {
            std::lock_guard lock(gState.mutex);
            phase    = gState.phase;
            status   = gState.status;
            version  = gState.version;
            server   = gState.server;
            notes    = gState.notes;
            progress = gState.progress;
        }

        Fill(dc, RECT {0, 0, kWidth, kHeight}, kBackground);
        // Header band with an accent line.
        Fill(dc, RECT {0, 0, kWidth, 96}, RGB(10, 15, 20));
        Fill(dc, RECT {0, 96, kWidth, 99}, kAccent);
        Text(dc, L"AvatarMP", RECT {30, 18, kWidth - 30, 66}, gTitleFont, kText, DT_LEFT | DT_SINGLELINE);
        Text(dc, L"Avatar: Frontiers of Pandora multiplayer  \u2014  closed beta", RECT {32, 62, kWidth - 30, 90}, gTextFont, kDim, DT_LEFT | DT_SINGLELINE);
        Text(dc, version.empty() ? L"" : L"Build " + version, RECT {kWidth - 330, 30, kWidth - 30, 54}, gSmallFont, kDim, DT_RIGHT | DT_SINGLELINE);
        Text(dc, server.empty() ? L"" : L"Server " + server, RECT {kWidth - 330, 54, kWidth - 30, 78}, gSmallFont, kDim, DT_RIGHT | DT_SINGLELINE);

        // What's new.
        RECT panel {30, 122, kWidth - 30, kHeight - 150};
        RoundFill(dc, panel, kPanel, 14);
        Text(dc, L"WHAT'S NEW", RECT {50, 136, kWidth - 50, 160}, gSmallFont, kAccent, DT_LEFT | DT_SINGLELINE);
        int y = 166;
        if (notes.empty()) {
            Text(dc, phase == Phase::Checking ? L"Loading..." : L"No notes for this build.", RECT {50, y, kWidth - 50, y + 24}, gTextFont, kDim, DT_LEFT | DT_SINGLELINE);
        }
        for (const auto &note : notes) {
            if (y > panel.bottom - 30) {
                break;
            }
            Text(dc, L"\u2022  " + note, RECT {50, y, kWidth - 50, y + 24}, gTextFont, kText, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            y += 26;
        }

        // Status and progress.
        const COLORREF statusColour = phase == Phase::Ready ? kGood : (phase == Phase::Failed || phase == Phase::NoGame ? kBad : kText);
        Text(dc, status, RECT {30, kHeight - 136, kWidth - 270, kHeight - 92}, gTextFont, statusColour, DT_LEFT | DT_WORDBREAK);
        RECT bar {30, kHeight - 78, kWidth - 270, kHeight - 64};
        RoundFill(dc, bar, kPanel, 8);
        if (progress > 0.0) {
            RECT filled = bar;
            filled.right = bar.left + static_cast<LONG>((bar.right - bar.left) * (progress > 1.0 ? 1.0 : progress));
            if (filled.right - filled.left >= 8) {
                RoundFill(dc, filled, phase == Phase::Ready ? kGood : kAccent, 8);
            }
        }

        // Play.
        const bool enabled = PlayEnabled();
        const std::wstring label = phase == Phase::Failed ? L"RETRY" : (phase == Phase::NoGame ? L"CHOOSE FOLDER" : L"PLAY");
        RoundFill(dc, gPlayButton, !enabled ? RGB(40, 52, 60) : (gHoverPlay ? kAccent : kAccentDark), 12);
        Text(dc, label, gPlayButton, gButtonFont, enabled ? RGB(255, 255, 255) : kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Footer.
        Text(dc, L"Game folder...", gFolderLink, gSmallFont, kAccent, DT_LEFT | DT_SINGLELINE);
        Text(dc, gGame.empty() ? L"" : gGame.wstring(), RECT {150, kHeight - 30, kWidth - 30, kHeight - 10}, gSmallFont, kDim, DT_LEFT | DT_SINGLELINE | DT_PATH_ELLIPSIS);

        BitBlt(target, 0, 0, kWidth, kHeight, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }

    bool ChooseGameFolder() {
        bool chosen          = false;
        IFileOpenDialog *dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
            DWORD options = 0;
            dlg->GetOptions(&options);
            dlg->SetOptions(options | FOS_PICKFOLDERS);
            dlg->SetTitle(L"The Avatar: Frontiers of Pandora folder (with afop.exe)");
            IShellItem *item = nullptr;
            if (SUCCEEDED(dlg->Show(gWindow)) && SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    if (HasGame(fs::path(path))) {
                        gGame              = fs::path(path);
                        gSettings["game"]  = Narrow(gGame.wstring());
                        WriteSettings(gIni, gSettings);
                        chosen = true;
                    }
                    else {
                        MessageBoxW(gWindow, L"There is no afop.exe in that folder.", L"AvatarMP", MB_OK | MB_ICONWARNING);
                    }
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dlg->Release();
        }
        return chosen;
    }

    void StartUpdate() {
        Set(Phase::Checking, L"Checking for updates...", 0.0);
        std::thread(UpdateThread).detach();
    }

    void Play() {
        Phase phase;
        {
            std::lock_guard lock(gState.mutex);
            phase = gState.phase;
        }
        if (phase == Phase::NoGame) {
            if (ChooseGameFolder()) {
                StartUpdate();
            }
            return;
        }
        if (phase == Phase::Failed) {
            StartUpdate();
            return;
        }
        const std::wstring launch = std::wstring(L"uplay://launch/") + kUbisoftGameId + L"/0";
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
            MessageBoxW(gWindow, L"Ubisoft Connect did not answer. Start the game yourself: AvatarMP is up to date.", L"AvatarMP", MB_OK | MB_ICONINFORMATION);
            return;
        }
        Set(Phase::Ready, L"Starting the game through Ubisoft Connect...", 1.0);
        SetTimer(gWindow, 1, 4000, nullptr);
    }

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(window, &paint);
            Paint(dc);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case kRefresh:
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        case kRestart: {
            // The new launcher takes over.
            STARTUPINFOW startup {sizeof(startup)};
            PROCESS_INFORMATION process {};
            std::wstring command = L"\"" + gNewLauncher + L"\" --updated";
            if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                DestroyWindow(window);
            }
            else {
                Set(Phase::Failed, L"The launcher was updated: start it again.");
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            const POINT at {LOWORD(lparam), HIWORD(lparam)};
            const bool hover = PtInRect(&gPlayButton, at) && PlayEnabled();
            const bool link  = PtInRect(&gFolderLink, at);
            SetCursor(LoadCursorW(nullptr, hover || link ? IDC_HAND : IDC_ARROW));
            if (hover != gHoverPlay) {
                gHoverPlay = hover;
                InvalidateRect(window, nullptr, FALSE);
            }
            TRACKMOUSEEVENT track {sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (gHoverPlay) {
                gHoverPlay = false;
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP: {
            const POINT at {LOWORD(lparam), HIWORD(lparam)};
            if (PtInRect(&gPlayButton, at) && PlayEnabled()) {
                Play();
            }
            else if (PtInRect(&gFolderLink, at)) {
                Phase phase;
                {
                    std::lock_guard lock(gState.mutex);
                    phase = gState.phase;
                }
                if (phase != Phase::Updating && phase != Phase::Checking && ChooseGameFolder()) {
                    StartUpdate();
                }
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                return TRUE; // set in WM_MOUSEMOVE
            }
            break;
        case WM_TIMER:
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    // --snapshot: the window with sample content, saved as a 24-bit BMP.
    void Snapshot(const fs::path &file) {
        {
            std::lock_guard lock(gState.mutex);
            gState.phase    = Phase::Updating;
            gState.status   = L"Downloading 2/3  AvatarMPClient.dll  (14.3 MB / 21.0 MB)";
            gState.version  = L"9f37fe5 2026-11-18T02:40Z";
            gState.server   = L"abc-def.gl.at.ply.gg:12345";
            gState.progress = 0.68;
            gState.notes    = {L"PvP: guns and bows now damage other players", L"Health bars under player names", L"Other players see your outfit",
                L"Starting loadout: six weapons and all ammo", L"New tabbed F8 menu", L"Fixed a freeze when a player respawns"};
        }
        gGame = L"C:\\Program Files (x86)\\Ubisoft\\Ubisoft Game Launcher\\games\\AFOP";
        HDC screen     = GetDC(nullptr);
        HDC dc         = CreateCompatibleDC(screen);
        BITMAPINFO info {};
        info.bmiHeader.biSize        = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth       = kWidth;
        info.bmiHeader.biHeight      = kHeight;
        info.bmiHeader.biPlanes      = 1;
        info.bmiHeader.biBitCount    = 24;
        info.bmiHeader.biCompression = BI_RGB;
        void *bits     = nullptr;
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old    = SelectObject(dc, bitmap);
        Paint(dc);
        GdiFlush();
        const DWORD stride = ((kWidth * 3 + 3) & ~3u);
        const DWORD size   = stride * kHeight;
        BITMAPFILEHEADER header {};
        header.bfType    = 0x4D42;
        header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        header.bfSize    = header.bfOffBits + size;
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(&header), sizeof(header));
        out.write(reinterpret_cast<const char *>(&info.bmiHeader), sizeof(info.bmiHeader));
        out.write(static_cast<const char *>(bits), size);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
    }
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    gTitleFont  = Font(40, FW_BOLD);
    gTextFont   = Font(17, FW_NORMAL);
    gSmallFont  = Font(14, FW_SEMIBOLD);
    gButtonFont = Font(22, FW_BOLD);

    int argc     = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::wstring(argv[i]) == L"--snapshot") {
            Snapshot(argv[i + 1]);
            return 0;
        }
    }

    // Left over from the last self-update.
    {
        std::error_code error;
        const fs::path previous = fs::path(ExePath().wstring() + L".old");
        for (int attempt = 0; attempt < 10 && fs::exists(previous, error); ++attempt) {
            if (fs::remove(previous, error)) {
                break;
            }
            Sleep(300);
        }
    }

    gIni      = ExePath().parent_path() / L"launcher.ini";
    gSettings = ReadSettings(gIni);
    gBase     = gSettings.count("url") ? gSettings["url"] : std::string(AVATARMP_UPDATE_URL);
    while (!gBase.empty() && gBase.back() == '/') {
        gBase.pop_back();
    }
    if (const auto it = gSettings.find("game"); it != gSettings.end() && HasGame(fs::path(Wide(it->second)))) {
        gGame = fs::path(Wide(it->second));
    }
    else {
        for (const auto &candidate : {ExePath().parent_path(), GameFolderFromUbisoft()}) {
            if (HasGame(candidate)) {
                gGame             = candidate;
                gSettings["game"] = Narrow(candidate.wstring());
                break;
            }
        }
    }
    WriteSettings(gIni, gSettings);

    // --update-only: the update without a window (tests, scripts); exit code 0 ready, 3 launcher
    // replaced (run it again), 1 failed.
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--update-only") {
            if (gBase.empty()) {
                return 1;
            }
            UpdateThread();
            if (!gNewLauncher.empty()) {
                return 3;
            }
            std::lock_guard lock(gState.mutex);
            return gState.phase == Phase::Ready ? 0 : 1;
        }
    }

    WNDCLASSW type {};
    type.lpfnWndProc   = WindowProc;
    type.hInstance     = instance;
    type.lpszClassName = L"AvatarMPLauncher";
    type.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon         = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassW(&type);
    RECT frame {0, 0, kWidth, kHeight};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&frame, style, FALSE);
    const int width = frame.right - frame.left, height = frame.bottom - frame.top;
    gWindow = CreateWindowW(L"AvatarMPLauncher", L"AvatarMP", style, (GetSystemMetrics(SM_CXSCREEN) - width) / 2, (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr, nullptr, instance, nullptr);
    ShowWindow(gWindow, show);
    UpdateWindow(gWindow);

    if (gBase.empty()) {
        Set(Phase::Failed, L"No update server set (url= in launcher.ini).");
    }
    else {
        StartUpdate();
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
