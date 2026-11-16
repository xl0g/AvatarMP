// AvatarMP launcher: brings a tester's game folder up to date with the published build, writes the
// server to connect to, then starts the game through Ubisoft Connect.
//
// The update server holds (scripts/publish_beta.sh):
//   manifest.txt      "version <text>", "server <host> <port>", then "file <sha256> <size> <path>"
//                     per file, paths relative to the game folder (where afop.exe is)
//   files/<sha256>    each file's content, named by its hash: never changes once written
// Files whose hash already matches are left alone; the others are downloaded, checked and put in
// place. launcher.ini beside the launcher may set url= (the update server) and game= (the game folder).

#include <windows.h>

#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
    constexpr const wchar_t *kUbisoftGameId = L"4740"; // Avatar: Frontiers of Pandora in Ubisoft Connect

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

    void Say(const std::string &line) {
        std::cout << line << std::endl;
    }

    [[noreturn]] void Fail(const std::string &why) {
        Say("");
        Say("ERREUR : " + why);
        Say("Appuie sur Entree pour fermer.");
        std::string ignored;
        std::getline(std::cin, ignored);
        ExitProcess(1);
    }

    fs::path ExeFolder() {
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        return fs::path(path).parent_path();
    }

    // launcher.ini: key=value lines.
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

    // Ubisoft Connect records where it installed the game.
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

    fs::path FindGameFolder(std::map<std::string, std::string> &settings) {
        if (const auto it = settings.find("game"); it != settings.end() && HasGame(fs::path(Wide(it->second)))) {
            return fs::path(Wide(it->second));
        }
        for (const auto &candidate : {ExeFolder(), GameFolderFromUbisoft()}) {
            if (HasGame(candidate)) {
                settings["game"] = Narrow(candidate.wstring());
                return candidate;
            }
        }
        Say("Je ne trouve pas le jeu (afop.exe).");
        for (;;) {
            Say("Colle le chemin du dossier qui contient afop.exe puis Entree :");
            std::string line;
            std::getline(std::cin, line);
            if (line.size() >= 2 && line.front() == '"' && line.back() == '"') {
                line = line.substr(1, line.size() - 2);
            }
            const fs::path folder(Wide(line));
            if (HasGame(folder)) {
                settings["game"] = Narrow(folder.wstring());
                return folder;
            }
            Say("Pas de afop.exe dans ce dossier.");
        }
    }

    // GET over HTTPS. With a file, the body is written there (with progress), else returned.
    bool Download(const std::string &url, std::string *body, const fs::path *file, uint64_t expected) {
        const std::wstring wide = Wide(url);
        URL_COMPONENTS parts {};
        parts.dwStructSize      = sizeof(parts);
        wchar_t host[256] {}, path[2048] {};
        parts.lpszHostName      = host;
        parts.dwHostNameLength  = 256;
        parts.lpszUrlPath       = path;
        parts.dwUrlPathLength   = 2048;
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) {
            return false;
        }
        HINTERNET session = WinHttpOpen(L"AvatarMPLauncher/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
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
        uint64_t received = 0;
        int shownPercent  = -1;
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
            received += read;
            if (file) {
                out.write(buffer.data(), read);
                if (expected > 0) {
                    const int percent = static_cast<int>(received * 100 / expected);
                    if (percent != shownPercent && percent % 10 == 0) {
                        shownPercent = percent;
                        std::cout << "  " << percent << "%\r" << std::flush;
                    }
                }
            }
            else {
                body->append(buffer.data(), read);
            }
        }
        if (request) {
            WinHttpCloseHandle(request);
        }
        if (connection) {
            WinHttpCloseHandle(connection);
        }
        if (session) {
            WinHttpCloseHandle(session);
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
        std::snprintf(text, sizeof(text), "%.1f Mo", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return text;
    }
} // namespace

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"AvatarMP");
    Say("AvatarMP - mise a jour");
    Say("");

    const fs::path iniFile = ExeFolder() / L"launcher.ini";
    auto settings          = ReadSettings(iniFile);
    std::string base       = settings.count("url") ? settings["url"] : std::string(AVATARMP_UPDATE_URL);
    if (base.empty()) {
        Fail("pas d'adresse de mise a jour (url= dans launcher.ini).");
    }
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    const fs::path game = FindGameFolder(settings);
    WriteSettings(iniFile, settings);
    Say("Jeu : " + Narrow(game.wstring()));

    std::string text;
    // The time in the query keeps any cache from handing out an old manifest.
    if (!Download(base + "/manifest.txt?t=" + std::to_string(GetTickCount64()), &text, nullptr, 0)) {
        Fail("impossible de joindre le serveur de mise a jour (" + base + ").");
    }
    const Manifest manifest = Parse(text);
    if (manifest.files.empty()) {
        Fail("le fichier de version publie est vide ou illisible.");
    }
    Say("Version publiee : " + manifest.version);

    // What differs from the published build.
    std::vector<const Entry *> needed;
    uint64_t total = 0;
    for (const auto &entry : manifest.files) {
        const fs::path target = game / fs::path(Wide(entry.path));
        std::error_code error;
        if (fs::exists(target, error) && fs::file_size(target, error) == entry.size && Sha256(target) == entry.sha) {
            continue;
        }
        needed.push_back(&entry);
        total += entry.size;
    }
    if (needed.empty()) {
        Say("Deja a jour.");
    }
    else {
        Say(std::to_string(needed.size()) + " fichier(s) a telecharger, " + Megabytes(total) + ".");
    }

    size_t index = 0;
    for (const Entry *entry : needed) {
        ++index;
        Say("[" + std::to_string(index) + "/" + std::to_string(needed.size()) + "] " + entry->path + " (" + Megabytes(entry->size) + ")");
        const fs::path target    = game / fs::path(Wide(entry->path));
        const fs::path temporary = fs::path(target.wstring() + L".download");
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
            ok = Download(base + "/files/" + entry->sha, nullptr, &temporary, entry->size) && Sha256(temporary) == entry->sha;
        }
        if (!ok) {
            fs::remove(temporary, error);
            Fail("telechargement rate pour " + entry->path + ".");
        }
        // A file in use (the game still running) cannot be replaced.
        if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(temporary, error);
            Fail("impossible de remplacer " + entry->path + " : ferme le jeu et relance le launcher.");
        }
    }

    // The server to connect to, read by the mod for its connect window.
    if (!manifest.host.empty()) {
        std::error_code error;
        fs::create_directories(game / L"AvatarMP", error);
        std::ofstream out(game / L"AvatarMP" / L"server.txt", std::ios::trunc);
        out << manifest.host << ' ' << manifest.port << '\n';
    }

    Say("");
    Say("Lancement du jeu via Ubisoft Connect...");
    const std::wstring launch = std::wstring(L"uplay://launch/") + kUbisoftGameId + L"/0";
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        Fail("Ubisoft Connect ne repond pas : lance le jeu toi-meme, le mod est a jour.");
    }
    Sleep(3000);
    return 0;
}
