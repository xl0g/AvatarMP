// AvatarMP launcher: a server browser (ui/index.html in a WebView2) that keeps the tester's game
// folder up to date with the published build, updates itself, and on "Connect" starts the game
// through Ubisoft Connect with the chosen server, which the mod joins at once (AvatarMP/connect.txt).
//
// The update server holds (scripts/publish_beta.sh):
//   manifest.txt      "version <text>", "server <host> <port>", "launcher <sha256> <size>",
//                     "note <text>" lines (what changed), then "file <sha256> <size> <path>" per
//                     file, paths relative to the game folder (where afop.exe is)
//   servers.txt       one server per line: "host|port|api host:port or empty|name|description|tag,tag"
//   files/<sha256>    each file's content, named by its hash: never changes once written
// Files whose hash already matches are left alone; the others are downloaded, checked and put in
// place. When the published launcher differs from this one, it replaces itself and restarts: testers
// keep the first AvatarMPLauncher.exe they were given. launcher.ini beside the launcher keeps url=
// (the update server), game= (the game folder) and nickname=; launcher.log says what it did.
//
// manifest.sig is the publisher's ECDSA P-256 / SHA-256 signature of manifest.txt (DER, as openssl
// writes it), checked against the key built in (update_key.h) before the manifest is read: an
// unsigned or altered manifest updates nothing. Its "serial" (the publish time) may never go back
// (launcher.ini manifest_serial), so an older signed build is not installed over a newer one.
// Session traces go only to the report URL built in, and only when the player turned reports on.
//
// --update-only: the update without a window (exit 0 ready, 3 launcher replaced, 1 failed).

#include <windows.h>

#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <wrl.h>

#include <bcrypt.h>

#include "WebView2.h"

#include "shared/constants.h"
#include "update_key.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {
    constexpr const wchar_t *kUbisoftGameId = L"4740"; // Avatar: Frontiers of Pandora in Ubisoft Connect
    constexpr int kUiResource               = 101;   // ui/index.html (launcher.rc)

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

    std::string JsonString(const std::string &text) {
        std::string out = "\"";
        for (const unsigned char c : text) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char escaped[8];
                    std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                    out += escaped;
                }
                else {
                    out += static_cast<char>(c);
                }
            }
        }
        return out + "\"";
    }

    // The value of a key in a flat JSON object (the page's messages, a server's answer), as text.
    std::string JsonField(const std::string &json, const std::string &key) {
        const auto at = json.find("\"" + key + "\"");
        if (at == std::string::npos) {
            return {};
        }
        auto colon = json.find(':', at);
        if (colon == std::string::npos) {
            return {};
        }
        ++colon;
        while (colon < json.size() && json[colon] == ' ') {
            ++colon;
        }
        if (colon < json.size() && json[colon] == '"') {
            std::string out;
            for (size_t i = colon + 1; i < json.size() && json[i] != '"'; ++i) {
                if (json[i] == '\\' && i + 1 < json.size()) {
                    ++i;
                }
                out += json[i];
            }
            return out;
        }
        const auto end = json.find_first_of(",}", colon);
        return json.substr(colon, end - colon);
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

    bool GameRunning() {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return false;
        }
        PROCESSENTRY32W entry {};
        entry.dwSize = sizeof(entry);
        bool found   = false;
        for (BOOL more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry)) {
            found = _wcsicmp(entry.szExeFile, L"afop.exe") == 0;
        }
        CloseHandle(snapshot);
        return found;
    }

    // GET over HTTP(S). With a file, the body is written there (progress reported), else returned.
    bool Download(const std::string &url, std::string *body, const fs::path *file, const std::function<void(uint64_t)> &progress, DWORD timeoutMs = 0) {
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
        HINTERNET session = WinHttpOpen(L"AvatarMPLauncher/3", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session && timeoutMs) {
            WinHttpSetTimeouts(session, static_cast<int>(timeoutMs), static_cast<int>(timeoutMs), static_cast<int>(timeoutMs), static_cast<int>(timeoutMs));
        }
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

    // POST over HTTP: true when the server answered 200.
    bool Post(const std::string &url, const std::string &body, DWORD timeoutMs) {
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
        HINTERNET session = WinHttpOpen(L"AvatarMPLauncher/3", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            WinHttpSetTimeouts(session, static_cast<int>(timeoutMs), static_cast<int>(timeoutMs), static_cast<int>(timeoutMs), static_cast<int>(timeoutMs));
        }
        HINTERNET connection = session ? WinHttpConnect(session, host, parts.nPort, 0) : nullptr;
        HINTERNET request    = connection ? WinHttpOpenRequest(connection, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
        const wchar_t *headers = L"Content-Type: text/plain\r\n";
        bool ok = request && WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), const_cast<char *>(body.data()), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) && WinHttpReceiveResponse(request, nullptr);
        if (ok) {
            DWORD status = 0, size = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
            ok = status == 200;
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

    bool Sha256Of(const std::string &data, unsigned char digest[32]) {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
            return false;
        }
        const bool ok = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char *>(data.data())), static_cast<ULONG>(data.size()), digest, 32) == 0;
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return ok;
    }

    // An ECDSA signature as openssl writes it (DER: SEQUENCE { INTEGER r, INTEGER s }) to the raw
    // r || s that BCrypt takes, each 32 bytes for P-256.
    bool SignatureToRaw(const std::string &der, unsigned char raw[64]) {
        const auto *d = reinterpret_cast<const unsigned char *>(der.data());
        const size_t n = der.size();
        if (n < 8 || d[0] != 0x30) {
            return false;
        }
        size_t at = 2;
        if (d[1] & 0x80) {
            if (d[1] != 0x81 || n < 3) {
                return false;
            }
            at = 3;
        }
        for (int part = 0; part < 2; ++part) {
            if (at + 2 > n || d[at] != 0x02) {
                return false;
            }
            size_t length = d[at + 1];
            at += 2;
            if (length == 0 || at + length > n) {
                return false;
            }
            size_t from = at;
            while (length > 32 && d[from] == 0) { // the sign byte DER puts before a high bit
                ++from;
                --length;
            }
            if (length > 32) {
                return false;
            }
            unsigned char *out = raw + part * 32;
            std::memset(out, 0, 32);
            std::memcpy(out + (32 - length), d + from, length);
            at = from + length;
        }
        return at == n;
    }

    // True when signature (manifest.sig) is the update key's signature of text (manifest.txt).
    bool VerifyManifest(const std::string &text, const std::string &signature) {
        unsigned char digest[32], raw[64];
        if (!Sha256Of(text, digest) || !SignatureToRaw(signature, raw)) {
            return false;
        }
        struct {
            BCRYPT_ECCKEY_BLOB header;
            unsigned char xy[64];
        } blob {};
        blob.header.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
        blob.header.cbKey   = 32;
        std::memcpy(blob.xy, AvatarMP::Launcher::kUpdatePublicKey, 64);
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_KEY_HANDLE key       = nullptr;
        bool ok                     = false;
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0) {
            if (BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, reinterpret_cast<PUCHAR>(&blob), sizeof(blob), 0) == 0) {
                ok = BCryptVerifySignature(key, nullptr, digest, sizeof(digest), raw, sizeof(raw), 0) == 0;
                BCryptDestroyKey(key);
            }
            BCryptCloseAlgorithmProvider(algorithm, 0);
        }
        return ok;
    }

    struct UrlParts {
        bool https = false;
        std::wstring host;
        INTERNET_PORT port = 0;
    };

    bool CrackUrl(const std::string &url, UrlParts &out) {
        const std::wstring wide = Wide(url);
        URL_COMPONENTS parts {};
        parts.dwStructSize     = sizeof(parts);
        wchar_t host[256] {};
        parts.lpszHostName     = host;
        parts.dwHostNameLength = 256;
        parts.dwUrlPathLength  = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) {
            return false;
        }
        out.https = parts.nScheme == INTERNET_SCHEME_HTTPS;
        out.host  = host;
        out.port  = parts.nPort;
        return !out.host.empty();
    }

    struct Entry {
        std::string sha;
        uint64_t size = 0;
        std::string path;
    };

    struct Manifest {
        uint64_t serial = 0; // the publish time (Unix seconds): never lower than the last accepted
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
            if (kind == "serial") {
                words >> manifest.serial;
            }
            else if (kind == "version") {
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

    std::string Megabytes(uint64_t bytes) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return text;
    }

    // ------------------------------------------------------------------------------------------
    // State shown by the page
    // ------------------------------------------------------------------------------------------

    struct Server {
        std::string host;
        int port = 0;
        std::string api; // "host:port" of its HTTP API, or empty
        std::string name, description;
        std::vector<std::string> tags;
        int online = -1; // -1 unknown, 0 down, 1 up
        int players = 0, max = 16, ping = -1;
    };

    struct State {
        std::mutex mutex;
        std::string phase  = "checking"; // checking, updating, ready, failed, nogame, launching, ingame
        std::string status = "Checking for updates...";
        double progress    = 0.0;
        std::string version;
        std::vector<std::string> notes;
        std::vector<Server> servers;
        std::string joining;
        bool gameStarted = false;
        std::string available; // a newer published build, seen while running
    };
    State gState;

    HWND gWindow = nullptr;
    ComPtr<ICoreWebView2Controller> gController;
    ComPtr<ICoreWebView2> gWebView;
    constexpr UINT kRefresh = WM_APP + 1;
    constexpr UINT kRestart = WM_APP + 2;
    constexpr UINT kShow    = WM_APP + 3; // wparam: SW_MINIMIZE or SW_RESTORE

    fs::path gGame;

    // afop.exe's PE timestamp read from disk (0 unreadable): every address the mod uses belongs to one
    // game build (shared/constants.h kGameVersion), and an Ubisoft update changes it.
    uint32_t GameBuildOnDisk() {
        std::ifstream in(gGame / L"afop.exe", std::ios::binary);
        char head[0x400] {};
        if (!in.read(head, sizeof(head))) {
            return 0;
        }
        uint32_t pe = 0;
        std::memcpy(&pe, head + 0x3C, 4);
        if (pe + 12 > sizeof(head) || std::memcmp(head + pe, "PE\0\0", 4) != 0) {
            return 0;
        }
        uint32_t stamp = 0;
        std::memcpy(&stamp, head + pe + 8, 4);
        return stamp;
    }

    fs::path gIni;
    std::map<std::string, std::string> gSettings;
    std::mutex gSettingsMutex;
    std::string gBase;
    Manifest gManifest;
    std::wstring gNewLauncher; // set when the launcher replaced itself
    std::atomic_bool gUpdating {false};

    void Log(const std::string &line) {
        static std::mutex mutex;
        std::lock_guard lock(mutex);
        std::ofstream out(ExePath().parent_path() / L"launcher.log", std::ios::app);
        SYSTEMTIME now;
        GetLocalTime(&now);
        char stamp[32];
        std::snprintf(stamp, sizeof(stamp), "[%02u:%02u:%02u] ", now.wHour, now.wMinute, now.wSecond);
        out << stamp << line << '\n';
    }

    std::string Setting(const std::string &key) {
        std::lock_guard lock(gSettingsMutex);
        const auto it = gSettings.find(key);
        return it == gSettings.end() ? std::string() : it->second;
    }

    void SetSetting(const std::string &key, const std::string &value) {
        std::lock_guard lock(gSettingsMutex);
        gSettings[key] = value;
        WriteSettings(gIni, gSettings);
    }

    void Refresh() {
        if (gWindow) {
            PostMessageW(gWindow, kRefresh, 0, 0);
        }
    }

    // Minimizes or restores the window from its own thread.
    void ShowLauncher(int command) {
        if (gWindow) {
            PostMessageW(gWindow, kShow, static_cast<WPARAM>(command), 0);
        }
    }

    void Set(const std::string &phase, const std::string &status, double progress = -1.0) {
        {
            std::lock_guard lock(gState.mutex);
            if (gState.status != status && phase != "updating") {
                Log(status);
            }
            gState.phase  = phase;
            gState.status = status;
            if (progress >= 0.0) {
                gState.progress = progress;
            }
        }
        Refresh();
    }

    std::string StateJson() {
        const std::string nickname   = Setting("nickname");
        const std::string launchMode = Setting("launch") == "uplay" ? "uplay" : "direct";
        const bool minimize          = Setting("minimize") != "off";
        const bool reports           = Setting("reports") == "on";
        std::lock_guard lock(gState.mutex);
        std::string json = "{";
        json += "\"phase\":" + JsonString(gState.phase);
        json += ",\"status\":" + JsonString(gState.status);
        char progress[32];
        std::snprintf(progress, sizeof(progress), "%.4f", gState.progress);
        json += ",\"progress\":" + std::string(progress);
        json += ",\"version\":" + JsonString(gState.version);
        json += ",\"available\":" + JsonString(gState.available);
        json += ",\"nickname\":" + JsonString(nickname);
        json += ",\"launchMode\":" + JsonString(launchMode);
        json += std::string(",\"minimizeWhilePlaying\":") + (minimize ? "true" : "false");
        json += std::string(",\"reports\":") + (reports ? "true" : "false");
        json += ",\"game\":" + JsonString(Narrow(gGame.wstring()));
        json += ",\"joining\":" + JsonString(gState.joining);
        json += std::string(",\"gameStarted\":") + (gState.gameStarted ? "true" : "false");
        json += ",\"notes\":[";
        for (size_t i = 0; i < gState.notes.size(); ++i) {
            json += (i ? "," : "") + JsonString(gState.notes[i]);
        }
        json += "],\"servers\":[";
        for (size_t i = 0; i < gState.servers.size(); ++i) {
            const Server &s = gState.servers[i];
            json += i ? ",{" : "{";
            json += "\"host\":" + JsonString(s.host) + ",\"port\":" + std::to_string(s.port) + ",\"name\":" + JsonString(s.name) + ",\"description\":" + JsonString(s.description);
            json += ",\"tags\":[";
            for (size_t t = 0; t < s.tags.size(); ++t) {
                json += (t ? "," : "") + JsonString(s.tags[t]);
            }
            json += "]";
            json += std::string(",\"online\":") + (s.online < 0 ? "null" : (s.online ? "true" : "false"));
            json += ",\"players\":" + std::to_string(s.players) + ",\"max\":" + std::to_string(s.max);
            json += ",\"ping\":" + (s.ping < 0 ? std::string("null") : std::to_string(s.ping)) + "}";
        }
        json += "]}";
        return json;
    }

    // ------------------------------------------------------------------------------------------
    // Servers
    // ------------------------------------------------------------------------------------------

    std::vector<Server> ParseServers(const std::string &text) {
        std::vector<Server> servers;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty() || line[0] == '#') {
                continue;
            }
            std::vector<std::string> fields;
            std::istringstream parts(line);
            std::string field;
            while (std::getline(parts, field, '|')) {
                fields.push_back(field);
            }
            if (fields.size() < 4) {
                continue;
            }
            Server server;
            server.host = fields[0];
            server.port = std::atoi(fields[1].c_str());
            server.api  = fields[2];
            server.name = fields[3];
            if (fields.size() > 4) {
                server.description = fields[4];
            }
            if (fields.size() > 5) {
                std::istringstream tags(fields[5]);
                std::string tag;
                while (std::getline(tags, tag, ',')) {
                    if (!tag.empty()) {
                        server.tags.push_back(tag);
                    }
                }
            }
            if (!server.host.empty() && server.port > 0) {
                servers.push_back(server);
            }
        }
        return servers;
    }

    // Each server's HTTP API (GET /avatarmp): online, players and a ping (the request's time).
    void QueryServers() {
        std::vector<Server> servers;
        {
            std::lock_guard lock(gState.mutex);
            servers = gState.servers;
        }
        for (auto &server : servers) {
            if (server.api.empty()) {
                continue;
            }
            std::string body;
            const ULONGLONG start = GetTickCount64();
            const bool ok         = Download("http://" + server.api + "/avatarmp?t=" + std::to_string(start), &body, nullptr, nullptr, 3000);
            server.online         = ok ? 1 : 0;
            server.ping           = ok ? static_cast<int>(GetTickCount64() - start) : -1;
            if (ok) {
                server.players = std::atoi(JsonField(body, "players").c_str());
                if (const int max = std::atoi(JsonField(body, "max_players").c_str()); max > 0) {
                    server.max = max;
                }
            }
        }
        {
            std::lock_guard lock(gState.mutex);
            for (auto &shown : gState.servers) {
                for (const auto &queried : servers) {
                    if (shown.host == queried.host && shown.port == queried.port) {
                        shown.online  = queried.online;
                        shown.players = queried.players;
                        shown.max     = queried.max;
                        shown.ping    = queried.ping;
                    }
                }
            }
        }
        Refresh();
    }

    void LoadServers() {
        std::string text;
        std::vector<Server> servers;
        if (Download(gBase + "/servers.txt?t=" + std::to_string(GetTickCount64()), &text, nullptr, nullptr, 8000)) {
            servers = ParseServers(text);
        }
        // Without a published list: the build's own server, if any.
        if (servers.empty() && !gManifest.host.empty()) {
            Server server;
            server.host        = gManifest.host;
            server.port        = gManifest.port;
            server.name        = "AvatarMP";
            server.description = "The beta server";
            servers.push_back(server);
        }
        {
            std::lock_guard lock(gState.mutex);
            gState.servers = servers;
        }
        Refresh();
        QueryServers();
    }

    // ------------------------------------------------------------------------------------------
    // Updating
    // ------------------------------------------------------------------------------------------

    // manifest.txt and manifest.sig, checked: false with the reason when the manifest is missing,
    // unsigned, signed by another key, or older than the last one accepted. A publish uploads the
    // signature just before the manifest, so a mismatched pair is fetched again after a moment.
    bool FetchManifest(Manifest &out, std::string &reason, DWORD timeoutMs) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt) {
                Sleep(3000);
            }
            const std::string stamp = std::to_string(GetTickCount64());
            std::string text, signature;
            if (!Download(gBase + "/manifest.txt?t=" + stamp, &text, nullptr, nullptr, timeoutMs)) {
                reason = "unreachable";
                return false;
            }
            if (!Download(gBase + "/manifest.sig?t=" + stamp, &signature, nullptr, nullptr, timeoutMs)) {
                reason = "unsigned";
                continue;
            }
            if (!VerifyManifest(text, signature)) {
                reason = "bad signature";
                continue;
            }
            Manifest manifest = Parse(text);
            const uint64_t accepted = std::strtoull(Setting("manifest_serial").c_str(), nullptr, 10);
            if (manifest.serial == 0) {
                reason = "no serial";
                return false;
            }
            if (manifest.serial < accepted) {
                reason = "older build (serial " + std::to_string(manifest.serial) + " < " + std::to_string(accepted) + ")";
                return false;
            }
            out = std::move(manifest);
            return true;
        }
        return false;
    }

    // The launcher replaces itself: Windows lets a running exe be renamed, not overwritten.
    bool UpdateLauncher() {
        const Entry &published = gManifest.launcher;
        if (published.sha.size() != 64 || Sha256(ExePath()) == published.sha) {
            return false;
        }
        Set("updating", "Updating the launcher...", 0.0);
        const fs::path self     = ExePath();
        const fs::path fresh    = fs::path(self.wstring() + L".new");
        const fs::path previous = fs::path(self.wstring() + L".old");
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
        Log("launcher updated to " + published.sha.substr(0, 12) + ", restarting");
        if (gWindow) {
            PostMessageW(gWindow, kRestart, 0, 0);
        }
        return true;
    }

    void SendReport(bool force = false);

    void UpdateThread() {
        gUpdating = true;
        // The time in the query keeps any cache from handing out an old manifest.
        std::string reason;
        if (!FetchManifest(gManifest, reason, 0)) {
            Log("manifest refused: " + reason);
            if (reason == "unreachable") {
                Set("failed", "Cannot reach the update server. Check your connection, then refresh.");
            }
            else if (reason.rfind("older build", 0) == 0) {
                Set("failed", "The update server offers an older build than the one installed: not installed. Refresh later.");
            }
            else {
                Set("failed", "The published build is not signed by AvatarMP (" + reason + "): nothing was updated. Refresh later.");
            }
            gUpdating = false;
            return;
        }
        SetSetting("manifest_serial", std::to_string(gManifest.serial));
        if (gManifest.files.empty()) {
            Set("failed", "The published build is empty or unreadable.");
            gUpdating = false;
            return;
        }
        {
            std::lock_guard lock(gState.mutex);
            gState.version   = gManifest.version;
            gState.notes     = gManifest.notes;
            gState.available.clear();
        }
        if (UpdateLauncher()) {
            return; // restarting
        }
        if (gWindow) {
            std::thread([] { SendReport(); }).detach();
            std::thread(LoadServers).detach();
        }
        if (!HasGame(gGame)) {
            Set("nogame", "Avatar: Frontiers of Pandora was not found. Choose its folder in Settings.");
            gUpdating = false;
            return;
        }

        Set("checking", "Checking your files...", 0.0);
        std::vector<const Entry *> needed;
        uint64_t total = 0;
        for (size_t i = 0; i < gManifest.files.size(); ++i) {
            const Entry &entry    = gManifest.files[i];
            const fs::path target = gGame / fs::path(Wide(entry.path));
            std::error_code error;
            if (!(fs::exists(target, error) && fs::file_size(target, error) == entry.size && Sha256(target) == entry.sha)) {
                needed.push_back(&entry);
                total += entry.size;
            }
            Set("checking", "Checking your files...", static_cast<double>(i + 1) / static_cast<double>(gManifest.files.size()));
        }

        uint64_t done = 0;
        for (size_t i = 0; i < needed.size(); ++i) {
            const Entry *entry       = needed[i];
            const fs::path target    = gGame / fs::path(Wide(entry->path));
            const fs::path temporary = fs::path(target.wstring() + L".download");
            std::error_code error;
            fs::create_directories(target.parent_path(), error);
            const std::string label = "Downloading " + std::to_string(i + 1) + "/" + std::to_string(needed.size()) + "  " + Narrow(fs::path(Wide(entry->path)).filename().wstring()) + "  (" +
                                      Megabytes(done) + " / " + Megabytes(total) + ")";
            Set("updating", label, total ? static_cast<double>(done) / static_cast<double>(total) : 0.0);
            bool ok = false;
            for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
                uint64_t received = 0;
                ok = Download(gBase + "/files/" + entry->sha, nullptr, &temporary, [&](uint64_t bytes) {
                    received += bytes;
                    {
                        std::lock_guard lock(gState.mutex);
                        gState.progress = total ? static_cast<double>(done + received) / static_cast<double>(total) : 0.0;
                    }
                    Refresh();
                }) && Sha256(temporary) == entry->sha;
            }
            if (!ok) {
                fs::remove(temporary, error);
                Set("failed", "Download failed for " + entry->path + ". Refresh to try again.");
                gUpdating = false;
                return;
            }
            // A file in use (a game still running, or one left in the background) cannot be replaced,
            // but it can be renamed aside: the new one then takes its name (the old copy is removed on
            // a later run).
            bool placed = MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
            if (!placed) {
                const fs::path aside = fs::path(target.wstring() + L".old");
                fs::remove(aside, error);
                placed = MoveFileExW(target.c_str(), aside.c_str(), MOVEFILE_REPLACE_EXISTING) && MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
                if (placed) {
                    Log("updated " + entry->path + " (the old one, in use, put aside)");
                    MoveFileExW(aside.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                }
            }
            if (!placed) {
                fs::remove(temporary, error);
                Set("failed", "Cannot replace " + entry->path + ": close the game, then refresh.");
                gUpdating = false;
                return;
            }
            done += entry->size;
            Log("updated " + entry->path);
        }
        Set("ready", needed.empty() ? "Up to date. Ready to play." : "Updated. Ready to play.", 1.0);
        gUpdating = false;
    }

    // Every minute while the launcher is open: a newer published build shows the Update button.
    // Every 10 s: a session's trace still to send once the game is closed (a launcher restarted by
    // its own update while the game ran never saw the game close).
    void WatchUpdates() {
        for (int tick = 1;; ++tick) {
            Sleep(10000);
            bool watching = false;
            {
                std::lock_guard lock(gState.mutex);
                watching = gState.phase == "launching" || gState.phase == "ingame";
            }
            if (!watching && Setting("report_pending") == "1" && !GameRunning()) {
                SendReport();
            }
            if (tick % 6 != 0 || gUpdating) {
                continue;
            }
            Manifest published;
            std::string reason;
            if (!FetchManifest(published, reason, 8000)) {
                continue;
            }
            bool changed = false;
            {
                std::lock_guard lock(gState.mutex);
                if (!published.version.empty() && published.version != gState.version && published.version != gState.available) {
                    gState.available = published.version;
                    changed          = true;
                }
            }
            if (changed) {
                Log("a newer build is published: " + published.version);
                Refresh();
            }
        }
    }

    void StartUpdate() {
        if (gUpdating.exchange(true)) {
            return;
        }
        Set("checking", "Checking for updates...", 0.0);
        std::thread(UpdateThread).detach();
    }

    // ------------------------------------------------------------------------------------------
    // Playing
    // ------------------------------------------------------------------------------------------

    // The mod's trace of a session goes to the report URL built in (AVATARMP_REPORT_URL, or the
    // update host's game API) when the game closes, crash or not, if the player turned reports on
    // in Settings (reports=on, off by default); "Send logs" sends on demand. Never to a server from
    // the list: those are anyone's. Where the trace stood at launch is kept in launcher.ini
    // (report_*), so a session the launcher did not see end is sent on its next start.
    std::vector<fs::path> TraceFiles() {
        std::vector<fs::path> files {gGame / L"AvatarMP" / L"trace.log"};
        wchar_t temp[MAX_PATH] {};
        if (GetTempPathW(MAX_PATH, temp)) {
            files.push_back(fs::path(temp) / L"avatarmp_trace.log");
        }
        return files;
    }

    void MarkReport() {
        const auto files = TraceFiles();
        std::error_code error;
        for (size_t i = 0; i < files.size(); ++i) {
            const auto size = fs::exists(files[i], error) ? fs::file_size(files[i], error) : 0;
            SetSetting("report_from" + std::to_string(i), std::to_string(error ? 0 : size));
        }
        SetSetting("report_pending", "1");
    }

    // The one place reports go: AVATARMP_REPORT_URL (code/launcher/report_url.txt), else, for an
    // http update host (a LAN or home server that also runs the game server), its game API.
    std::string ReportUrl() {
        if (const std::string url = AVATARMP_REPORT_URL; !url.empty()) {
            return url;
        }
        UrlParts update;
        if (!CrackUrl(AVATARMP_UPDATE_URL, update) || update.https) {
            return {};
        }
        return "http://" + Narrow(update.host) + ":27015/avatarmp/report";
    }

    bool StartsWithNoCase(const std::string &text, size_t at, const std::string &prefix) {
        if (at + prefix.size() > text.size()) {
            return false;
        }
        for (size_t i = 0; i < prefix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(text[at + i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
                return false;
            }
        }
        return true;
    }

    void ReplaceNoCase(std::string &text, const std::string &what, const std::string &with) {
        if (what.empty()) {
            return;
        }
        for (size_t at = 0; at < text.size();) {
            if (StartsWithNoCase(text, at, what)) {
                text.replace(at, what.size(), with);
                at += with.size();
            }
            else {
                ++at;
            }
        }
    }

    // What is sent never names the player's account: C:\Users\<name> becomes %USERPROFILE%,
    // Z:\home\<name> and /home/<name> (Wine, Proton) become ~, and the Windows user name <user>.
    std::string ScrubUserPaths(std::string text) {
        wchar_t profile[MAX_PATH] {};
        if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH)) {
            ReplaceNoCase(text, Narrow(profile), "%USERPROFILE%"); // a name with spaces included
        }
        struct Pattern {
            const char *marker;
            const char *with;
        };
        for (const Pattern &pattern : {Pattern {"\\users\\", "%USERPROFILE%"}, Pattern {"/users/", "%USERPROFILE%"}, Pattern {"\\home\\", "~"}, Pattern {"/home/", "~"}}) {
            const std::string marker = pattern.marker;
            for (size_t at = 0; at < text.size();) {
                if (!StartsWithNoCase(text, at, marker)) {
                    ++at;
                    continue;
                }
                size_t start = at;
                if (start >= 2 && text[start - 1] == ':' && std::isalpha(static_cast<unsigned char>(text[start - 2]))) {
                    start -= 2; // the drive letter
                }
                size_t end = at + marker.size();
                while (end < text.size() && std::strchr("\\/\"'\r\n\t :;|<>", text[end]) == nullptr) {
                    ++end;
                }
                if (end == at + marker.size()) {
                    at = end;
                    continue;
                }
                text.replace(start, end - start, pattern.with);
                at = start + std::strlen(pattern.with);
            }
        }
        wchar_t user[256] {};
        DWORD size = 256;
        if (GetUserNameW(user, &size)) {
            const std::string name = Narrow(user);
            if (name.size() >= 3) {
                ReplaceNoCase(text, name, "<user>");
            }
        }
        return text;
    }

    // force (the Send logs button): the end of the traces and of launcher.log, whatever was sent
    // before. Without force, only when the player turned reports on.
    void SendReport(bool force) {
        static std::mutex sending;
        std::lock_guard lock(sending);
        const std::string url = ReportUrl();
        if (!force && Setting("reports") != "on") {
            if (Setting("report_pending") == "1") {
                SetSetting("report_pending", "");
            }
            return;
        }
        if (url.empty() || (!force && GameRunning())) {
            if (force) {
                Set("ready", "This launcher has no report server set.", 1.0);
            }
            return;
        }
        std::string trace;
        const auto files = TraceFiles();
        for (size_t i = 0; i < files.size(); ++i) {
            std::error_code error;
            if (!fs::exists(files[i], error)) {
                continue;
            }
            const uint64_t size = fs::file_size(files[i], error);
            uint64_t from       = force ? 0 : std::strtoull(Setting("report_from" + std::to_string(i)).c_str(), nullptr, 10);
            if (error || size == from) {
                continue;
            }
            if (from > size) {
                from = 0; // the file was cleared since
            }
            constexpr uint64_t kMax = 1536 * 1024; // the end of the session matters most
            if (size - from > kMax) {
                from = size - kMax;
            }
            std::ifstream in(files[i], std::ios::binary);
            in.seekg(static_cast<std::streamoff>(from));
            std::string part(static_cast<size_t>(size - from), '\0');
            in.read(part.data(), static_cast<std::streamsize>(part.size()));
            part.resize(static_cast<size_t>(in.gcount()));
            trace += "==== " + files[i].filename().string() + " from byte " + std::to_string(from) + " ====\n" + part + "\n";
        }
        if (force) {
            std::error_code error;
            const fs::path log = ExePath().parent_path() / L"launcher.log";
            const uint64_t size = fs::exists(log, error) ? fs::file_size(log, error) : 0;
            if (size && !error) {
                const uint64_t from = size > 64 * 1024 ? size - 64 * 1024 : 0;
                std::ifstream in(log, std::ios::binary);
                in.seekg(static_cast<std::streamoff>(from));
                std::string part(static_cast<size_t>(size - from), '\0');
                in.read(part.data(), static_cast<std::streamsize>(part.size()));
                part.resize(static_cast<size_t>(in.gcount()));
                trace += "==== launcher.log from byte " + std::to_string(from) + " ====\n" + part + "\n";
            }
        }
        // Crash reports (exception, faulting stack, last steps) written since the last report sent.
        int64_t newestCrash = std::strtoll(Setting("report_crash_time").c_str(), nullptr, 10);
        const int64_t sentCrash = force ? 0 : newestCrash;
        bool crashReport = false;
        {
            std::vector<fs::path> dirs {gGame / L"AvatarMP" / L"crashes"};
            wchar_t temp[MAX_PATH] {};
            if (GetTempPathW(MAX_PATH, temp)) {
                dirs.push_back(fs::path(temp) / L"avatarmp_crashes");
            }
            for (const auto &dir : dirs) {
                std::error_code error;
                for (const auto &entry : fs::directory_iterator(dir, error)) {
                    if (entry.path().extension() != L".txt") {
                        continue;
                    }
                    const int64_t written = entry.last_write_time(error).time_since_epoch().count();
                    if (error || written <= sentCrash) {
                        continue;
                    }
                    std::ifstream in(entry.path(), std::ios::binary);
                    std::string part(64 * 1024, '\0');
                    in.read(part.data(), static_cast<std::streamsize>(part.size()));
                    part.resize(static_cast<size_t>(in.gcount()));
                    trace += "==== crash report " + entry.path().filename().string() + " ====\n" + part + "\n";
                    newestCrash = std::max(newestCrash, written);
                    crashReport = true;
                }
            }
        }
        if (trace.empty()) {
            Log("no trace to report");
            if (!force) {
                SetSetting("report_pending", "");
            }
            return;
        }
        // Rough guess for the file name; the trace says what happened.
        const bool crash = crashReport || trace.find("exception c0000005") != std::string::npos || trace.find("exception c0000409") != std::string::npos ||
                           trace.find("exception c00000fd") != std::string::npos;
        std::string head = "launcher " + gState.version + ", game folder " + Narrow(gGame.wstring()) + "\n";
        std::string nickname = Setting("nickname");
        std::string query;
        for (const unsigned char c : nickname) {
            if (std::isalnum(c) || c == '-' || c == '_') {
                query += static_cast<char>(c);
            }
        }
        const bool sent = Post(url + "?name=" + (query.empty() ? "player" : query) + (force ? "_manual" : "") + "&crash=" + (crash ? "1" : "0"), ScrubUserPaths(head + trace), 15000);
        Log(std::string(sent ? "sent" : "could not send") + " the session's trace (" + std::to_string(trace.size()) + " bytes) to " + url);
        // Kept for another try (every 10 s) until it went.
        if (sent) {
            SetSetting("report_crash_time", std::to_string(newestCrash));
        }
        if (sent && !force) {
            SetSetting("report_pending", "");
        }
        if (force) {
            Set("ready", sent ? "Logs sent. Thank you!" : "Could not send the logs: is the server up?", 1.0);
        }
    }

    // Waits for the game to start, then to close, and shows the browser again.
    void WatchGame() {
        bool seen = false;
        for (int second = 0;; ++second) {
            Sleep(1000);
            {
                std::lock_guard lock(gState.mutex);
                if (gState.phase != "launching" && gState.phase != "ingame") {
                    return; // back to the browser by hand
                }
            }
            const bool running = GameRunning();
            if (running && !seen) {
                seen = true;
                {
                    std::lock_guard lock(gState.mutex);
                    gState.gameStarted = true;
                }
                Set("launching", "The game is starting...");
                if (Setting("minimize") != "off") {
                    ShowLauncher(SW_MINIMIZE);
                }
                // The mod joins on its own; give it time before calling it "in game".
                std::thread([] {
                    Sleep(25000);
                    {
                        std::lock_guard lock(gState.mutex);
                        if (gState.phase == "launching") {
                            gState.phase  = "ingame";
                            gState.status = "Playing.";
                        }
                    }
                    Refresh();
                }).detach();
            }
            if (seen && !running) {
                std::thread([] { SendReport(); }).detach();
                Set("ready", "Welcome back.", 1.0);
                ShowLauncher(SW_RESTORE);
                return;
            }
            if (!seen && second > 120) {
                Set("ready", "The game did not start. Is Ubisoft Connect running?", 1.0);
                return;
            }
        }
    }

    // The shared baseline save (data/baseline.save, published as AvatarMP/baseline.save): a late
    // base-game save whose progression opens what freeroam needs (ikran, mounts, regions). Every save
    // slot of the game's Ubisoft save folders (savegames/<account>/<product>/*.save) is replaced by it
    // before the game starts; the player's own is kept once beside it as *.save.before-avatarmp.
    // Multiplayer sessions never write it (the client blocks saving).
    void InstallBaselineSave() {
        std::error_code error;
        const fs::path baseline = gGame / L"AvatarMP" / L"baseline.save";
        if (!fs::exists(baseline, error)) {
            return;
        }
        const std::string wanted = Sha256(baseline);
        // Ubisoft Connect keeps the saves in its own folder (savegames/<account>/<product>), not the
        // game's: where it is installed (registry), beside games/ for a game installed under it, or
        // its default folder.
        std::vector<fs::path> roots;
        {
            wchar_t value[MAX_PATH] {};
            DWORD size = sizeof(value);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ubisoft\\Launcher", L"InstallDir", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, value, &size) == ERROR_SUCCESS) {
                roots.push_back(fs::path(value) / L"savegames");
            }
        }
        // Ubisoft Connect's running program, when it runs: its folder.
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
                        roots.push_back(fs::path(image).parent_path() / L"savegames");
                    }
                    CloseHandle(process);
                }
            }
            CloseHandle(snapshot);
        }
        roots.push_back(gGame.parent_path().parent_path() / L"savegames");
        if (const wchar_t *programs = _wgetenv(L"ProgramFiles(x86)")) {
            roots.push_back(fs::path(programs) / L"Ubisoft" / L"Ubisoft Game Launcher" / L"savegames");
        }
        int installed = 0, already = 0, accounts = 0;
        std::vector<fs::path> seen;
        for (const fs::path &root : roots) {
            if (!fs::is_directory(root, error) || std::find(seen.begin(), seen.end(), fs::weakly_canonical(root, error)) != seen.end()) {
                continue;
            }
            seen.push_back(fs::weakly_canonical(root, error));
            for (const auto &account : fs::directory_iterator(root, error)) {
                if (!account.is_directory(error)) {
                    continue;
                }
                ++accounts;
                // An account that never saved this game: its slot made (the game names it after the
                // account), so the game starts from the baseline instead of having no profile.
                bool hasSlot = false;
                for (const wchar_t *product : {L"4740", L"5093"}) {
                    for (const auto &file : fs::directory_iterator(account.path() / product, error)) {
                        hasSlot = hasSlot || file.path().extension() == L".save";
                    }
                }
                if (!hasSlot) {
                    const fs::path folder = account.path() / L"4740";
                    const fs::path slot   = folder / (account.path().filename().wstring() + L".save");
                    fs::create_directories(folder, error);
                    if (fs::copy_file(baseline, slot, fs::copy_options::overwrite_existing, error)) {
                        ++installed;
                        Log("baseline save made in " + Narrow(slot.wstring()) + " (the account had no save)");
                    }
                    else {
                        Log("baseline save NOT made in " + Narrow(slot.wstring()) + ": " + error.message());
                    }
                    continue;
                }
                for (const wchar_t *product : {L"4740", L"5093"}) {
                    const fs::path folder = account.path() / product;
                    if (!fs::is_directory(folder, error)) {
                        continue;
                    }
                    for (const auto &file : fs::directory_iterator(folder, error)) {
                        if (file.path().extension() != L".save") {
                            continue;
                        }
                        if (Sha256(file.path()) == wanted) {
                            ++already;
                            continue;
                        }
                        const fs::path kept = fs::path(file.path().wstring() + L".before-avatarmp");
                        if (!fs::exists(kept, error)) {
                            fs::copy_file(file.path(), kept, error);
                        }
                        if (fs::copy_file(baseline, file.path(), fs::copy_options::overwrite_existing, error)) {
                            ++installed;
                            Log("baseline save installed in " + Narrow(file.path().wstring()) + " (the previous one kept as .before-avatarmp)");
                        }
                        else {
                            Log("baseline save NOT installed in " + Narrow(file.path().wstring()) + ": " + error.message());
                        }
                    }
                }
            }
        }
        if (!installed && !already) {
            std::string where;
            for (const fs::path &root : roots) {
                where += (where.empty() ? "" : ", ") + Narrow(root.wstring());
            }
            Log(accounts ? "baseline save: not installed (see above)" : "baseline save: no Ubisoft account folder in " + where + " (start the game once from Ubisoft Connect)");
        }
    }

    void Connect(const std::string &host, int port, const std::string &name) {
        {
            std::lock_guard lock(gState.mutex);
            if (gState.phase != "ready") {
                return;
            }
        }
        if (host.empty() || port <= 0 || !HasGame(gGame)) {
            return;
        }
        std::string nickname = Setting("nickname");
        if (nickname.empty()) {
            nickname = "Player";
        }
        // The mod reads it on start and joins at once.
        std::error_code error;
        fs::create_directories(gGame / L"AvatarMP", error);
        {
            std::ofstream out(gGame / L"AvatarMP" / L"connect.txt", std::ios::trunc);
            out << host << ' ' << port << ' ' << nickname << '\n';
        }
        {
            std::ofstream out(gGame / L"AvatarMP" / L"server.txt", std::ios::trunc);
            out << host << ' ' << port << '\n';
        }
        {
            std::lock_guard lock(gState.mutex);
            gState.joining     = name;
            gState.gameStarted = GameRunning();
        }
        MarkReport();
        Log("connect to " + name + " (" + host + ":" + std::to_string(port) + ") as " + nickname);
        // A game this build was not made for crashes on its first hooked function: said here instead.
        if (const uint32_t build = GameBuildOnDisk(), wanted = static_cast<uint32_t>(std::strtoul(AvatarMP::Shared::kGameVersion, nullptr, 16)); build && build != wanted) {
            char text[256];
            std::snprintf(text, sizeof(text), "This game version (build %08x) is not supported yet: AvatarMP is made for build %08x. An update of AvatarMP will follow the game's.", build, wanted);
            Log(text);
            Set("ready", text);
            return;
        }
        InstallBaselineSave();
        // launch=direct (the default): afop.exe started here; launch=uplay: through Ubisoft Connect.
        if (Setting("launch") == "uplay") {
            const std::wstring launch = std::wstring(L"uplay://launch/") + kUbisoftGameId + L"/0";
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
                Set("ready", "Ubisoft Connect did not answer. Start the game yourself: it will join " + name + ".");
                return;
            }
            Set("launching", "Starting the game through Ubisoft Connect...");
        }
        else {
            const std::wstring exe = (gGame / L"afop.exe").wstring();
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, gGame.wstring().c_str(), SW_SHOWNORMAL)) <= 32) {
                Set("ready", "The game could not be started. Start afop.exe yourself: it will join " + name + ".");
                return;
            }
            Set("launching", "Starting the game...");
        }
        std::thread(WatchGame).detach();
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
                        gGame = fs::path(path);
                        SetSetting("game", Narrow(gGame.wstring()));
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

    // A message from the page: {"type": ..., ...}.
    void OnPageMessage(const std::string &json) {
        const std::string type = JsonField(json, "type");
        if (type == "ready") {
            Refresh();
        }
        else if (type == "connect") {
            Connect(JsonField(json, "host"), std::atoi(JsonField(json, "port").c_str()), JsonField(json, "name"));
        }
        else if (type == "refresh") {
            std::string phase;
            {
                std::lock_guard lock(gState.mutex);
                phase = gState.phase;
            }
            if (phase == "failed" || phase == "nogame") {
                StartUpdate();
            }
            else {
                std::thread(LoadServers).detach();
            }
        }
        else if (type == "update") {
            std::string phase;
            {
                std::lock_guard lock(gState.mutex);
                phase = gState.phase;
            }
            if (phase == "ready" || phase == "failed") {
                StartUpdate(); // a new launcher restarts itself, with the rights this one has
            }
        }
        else if (type == "sendLogs") {
            Set("ready", "Sending the logs...", 1.0);
            std::thread([] { SendReport(true); }).detach();
        }
        else if (type == "nickname") {
            std::string name = JsonField(json, "value");
            if (name.size() > 32) {
                name.resize(32);
            }
            SetSetting("nickname", name);
            SetSetting("nickname_chosen", "1");
            Refresh();
        }
        else if (type == "chooseFolder") {
            if (!gUpdating && ChooseGameFolder()) {
                StartUpdate();
            }
            Refresh();
        }
        else if (type == "launchMode") {
            SetSetting("launch", JsonField(json, "value") == "uplay" ? "uplay" : "direct");
            Refresh();
        }
        else if (type == "minimize") {
            // minimize=on (the default): the window gets out of the way while the game runs.
            SetSetting("minimize", JsonField(json, "value") == "off" ? "off" : "on");
            Refresh();
        }
        else if (type == "reports") {
            // reports=on: each session's trace goes to the report server when the game closes.
            SetSetting("reports", JsonField(json, "value") == "on" ? "on" : "off");
            Refresh();
        }
        else if (type == "back") {
            Set("ready", "Ready to play.", 1.0);
        }
    }

    // ------------------------------------------------------------------------------------------
    // Window and WebView2
    // ------------------------------------------------------------------------------------------

    std::wstring PageHtml() {
        HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(kUiResource), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
        HGLOBAL data   = resource ? LoadResource(nullptr, resource) : nullptr;
        if (!data) {
            return L"<html><body style='background:#000;color:#fff'>The launcher's page is missing.</body></html>";
        }
        const char *bytes = static_cast<const char *>(LockResource(data));
        return Wide(std::string(bytes, SizeofResource(nullptr, resource)));
    }

    void ResizeView() {
        if (gController) {
            RECT bounds;
            GetClientRect(gWindow, &bounds);
            gController->put_Bounds(bounds);
        }
    }

    bool OpenableLink(const std::string &uri) {
        UrlParts link, update;
        if (!CrackUrl(uri, link)) {
            return false;
        }
        if (link.https) {
            return StartsWithNoCase(uri, 0, "https://");
        }
        return StartsWithNoCase(uri, 0, "http://") && CrackUrl(gBase, update) && !update.https && _wcsicmp(link.host.c_str(), update.host.c_str()) == 0;
    }

    void CreateWebView() {
        wchar_t local[MAX_PATH] {};
        SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local);
        const std::wstring userData = std::wstring(local) + L"\\AvatarMP\\WebView2";
        const HRESULT result = CreateCoreWebView2EnvironmentWithOptions(nullptr, userData.c_str(), nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT status, ICoreWebView2Environment *environment) -> HRESULT {
                if (FAILED(status) || !environment) {
                    return S_OK;
                }
                environment->CreateCoreWebView2Controller(gWindow, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([](HRESULT status, ICoreWebView2Controller *controller) -> HRESULT {
                    if (FAILED(status) || !controller) {
                        return S_OK;
                    }
                    gController = controller;
                    gController->get_CoreWebView2(&gWebView);
                    ComPtr<ICoreWebView2Settings> settings;
                    if (SUCCEEDED(gWebView->get_Settings(&settings))) {
                        settings->put_AreDevToolsEnabled(FALSE);
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                    }
                    ComPtr<ICoreWebView2Controller2> controller2;
                    if (SUCCEEDED(gController.As(&controller2))) {
                        controller2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR {255, 7, 11, 16});
                    }
                    EventRegistrationToken token;
                    gWebView->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                        LPWSTR message = nullptr;
                        if (SUCCEEDED(args->TryGetWebMessageAsString(&message)) && message) {
                            OnPageMessage(Narrow(message));
                            CoTaskMemFree(message);
                        }
                        return S_OK;
                    }).Get(), &token);
                    // Links open in the browser, not here: https only, or http to the update host (a LAN
                    // server without a certificate). Never another scheme (file:, ms-*:, a program).
                    gWebView->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
                        LPWSTR uri = nullptr;
                        if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                            if (OpenableLink(Narrow(uri))) {
                                ShellExecuteW(nullptr, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
                            }
                            else {
                                Log("link not opened: " + Narrow(uri));
                            }
                            CoTaskMemFree(uri);
                        }
                        args->put_Handled(TRUE);
                        return S_OK;
                    }).Get(), &token);
                    ResizeView();
                    gWebView->NavigateToString(PageHtml().c_str());
                    return S_OK;
                }).Get());
                return S_OK;
            }).Get());
        if (FAILED(result)) {
            Log("WebView2 is missing");
            if (MessageBoxW(gWindow, L"AvatarMP needs the Microsoft Edge WebView2 Runtime (included in Windows 10 and 11).\n\nOpen the download page?", L"AvatarMP", MB_YESNO | MB_ICONWARNING) == IDYES) {
                ShellExecuteW(nullptr, L"open", L"https://developer.microsoft.com/microsoft-edge/webview2/", nullptr, nullptr, SW_SHOWNORMAL);
            }
            PostQuitMessage(1);
        }
    }

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_SIZE:
            ResizeView();
            return 0;
        case WM_GETMINMAXINFO: {
            auto *info             = reinterpret_cast<MINMAXINFO *>(lparam);
            info->ptMinTrackSize.x = 960;
            info->ptMinTrackSize.y = 600;
            return 0;
        }
        case kRefresh:
            if (gWebView) {
                gWebView->PostWebMessageAsString(Wide(StateJson()).c_str());
            }
            return 0;
        case kShow:
            if (wparam == SW_RESTORE) {
                if (IsIconic(window)) {
                    ShowWindow(window, SW_RESTORE);
                }
                SetForegroundWindow(window);
            }
            else {
                ShowWindow(window, static_cast<int>(wparam));
            }
            return 0;
        case kRestart: {
            // The new launcher takes over.
            STARTUPINFOW startup {};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION process {};
            std::wstring command = L"\"" + gNewLauncher + L"\" --updated";
            if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                DestroyWindow(window);
            }
            else {
                Set("failed", "The launcher was updated: start it again.");
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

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
    // The default nickname is Player#### (kept), not the Windows user name (which earlier launchers
    // used: replaced unless the player typed it).
    {
        wchar_t user[256] {};
        DWORD size = 256;
        GetUserNameW(user, &size);
        const auto it      = gSettings.find("nickname");
        const bool chosen  = gSettings.count("nickname_chosen") && gSettings.at("nickname_chosen") == "1";
        if (it == gSettings.end() || it->second.empty() || (it->second == Narrow(user) && !chosen)) {
            std::random_device random;
            char name[16];
            std::snprintf(name, sizeof(name), "Player%04u", static_cast<unsigned>(random() % 10000));
            gSettings["nickname"] = name;
        }
    }
    WriteSettings(gIni, gSettings);

    int argc       = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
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
            return gState.phase == "ready" ? 0 : 1;
        }
    }

    WNDCLASSW type {};
    type.lpfnWndProc   = WindowProc;
    type.hInstance     = instance;
    type.lpszClassName = L"AvatarMPLauncher";
    type.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon         = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.hbrBackground = CreateSolidBrush(RGB(7, 11, 16));
    RegisterClassW(&type);
    const int width = 1120, height = 700;
    gWindow = CreateWindowW(L"AvatarMPLauncher", L"AvatarMP", WS_OVERLAPPEDWINDOW, (GetSystemMetrics(SM_CXSCREEN) - width) / 2, (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr, nullptr, instance, nullptr);
    // A dark title bar (Windows 10 2004+ / 11).
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(gWindow, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    ShowWindow(gWindow, show);
    UpdateWindow(gWindow);
    CreateWebView();

    if (gBase.empty()) {
        Set("failed", "No update server set (url= in launcher.ini).");
    }
    else {
        StartUpdate();
        std::thread(WatchUpdates).detach();
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
