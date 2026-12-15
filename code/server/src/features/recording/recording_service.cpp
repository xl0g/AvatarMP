#include "recording_service.h"

#include "shared/rpc/animation_state.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/shots.h"

#include <core_modules.h>
#include <integrations/server/instance.h>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>
#include <utils/task_scheduler.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace AvatarMP::Features::Recording {
    namespace {
        namespace fs = std::filesystem;
        using Shared::Entities::PlayerEntity;
        using Shared::Entities::PlayerLook;
        using Shared::Entities::PlayerMount;
        using Shared::Entities::PlayerWeapon;

        constexpr const char *kFolder        = "recordings";
        constexpr uint16_t kVersion          = 1;
        constexpr size_t kKeepFiles          = 30;
        constexpr uintmax_t kMaxTotalBytes   = 2ull << 30;  // 2 GB for the folder
        constexpr uint64_t kMaxFileBytes     = 1ull << 30;  // one session stops being written past 1 GB
        constexpr size_t kPoseSize           = 54;
        constexpr double kFlushSeconds       = 1.0;
        // `here`: the replay's first pose this far to the anchor's side.
        constexpr float kHereSide = 2.5f;
        // Arrows: the launch position in each 0xD0 launch record (docs/re/arrows.md, L+0x68).
        constexpr size_t kArrowRecordSize     = 0xD0;
        constexpr size_t kArrowLaunchPosition = 0x68;

        std::shared_ptr<spdlog::logger> Log() {
            return Framework::Logging::GetLogger("Recording");
        }

        double Seconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
            auto *net = server.GetNetworkingEngine()->GetNetworkServer();
            return net ? net->GetReplicationManager() : nullptr;
        }

        template <typename T>
        void Put(std::string &out, const T &value) {
            out.append(reinterpret_cast<const char *>(&value), sizeof(T));
        }

        template <typename T>
        bool Get(const char *&p, const char *end, T &value) {
            if (static_cast<size_t>(end - p) < sizeof(T)) {
                return false;
            }
            std::memcpy(&value, p, sizeof(T));
            p += sizeof(T);
            return true;
        }

        std::string EncodePose(const RecordingService::PoseState &pose) {
            std::string out;
            out.reserve(kPoseSize);
            for (int i = 0; i < 3; ++i) {
                Put(out, pose.position[i]);
            }
            for (int i = 0; i < 3; ++i) {
                Put(out, pose.velocity[i]);
            }
            Put(out, pose.rotation.w);
            Put(out, pose.rotation.x);
            Put(out, pose.rotation.y);
            Put(out, pose.rotation.z);
            Put(out, pose.crouched);
            Put(out, pose.airType);
            Put(out, pose.traversal);
            Put(out, pose.charged);
            Put(out, pose.jumps);
            Put(out, pose.health);
            Put(out, pose.maxHealth);
            return out;
        }

        bool DecodePose(const std::string &data, RecordingService::PoseState &pose) {
            if (data.size() != kPoseSize) {
                return false;
            }
            const char *p = data.data(), *end = p + data.size();
            for (int i = 0; i < 3; ++i) {
                Get(p, end, pose.position[i]);
            }
            for (int i = 0; i < 3; ++i) {
                Get(p, end, pose.velocity[i]);
            }
            Get(p, end, pose.rotation.w);
            Get(p, end, pose.rotation.x);
            Get(p, end, pose.rotation.y);
            Get(p, end, pose.rotation.z);
            Get(p, end, pose.crouched);
            Get(p, end, pose.airType);
            Get(p, end, pose.traversal);
            Get(p, end, pose.charged);
            Get(p, end, pose.jumps);
            Get(p, end, pose.health);
            return Get(p, end, pose.maxHealth);
        }

        template <typename T>
        bool DecodeRaw(const std::string &data, T &value) {
            if (data.size() != sizeof(T)) {
                return false;
            }
            std::memcpy(&value, data.data(), sizeof(T));
            return true;
        }

        std::string SafeName(const std::string &nickname) {
            std::string name;
            for (const unsigned char c : nickname) {
                if (std::isalnum(c) || c == '-') {
                    name.push_back(static_cast<char>(c));
                }
            }
            if (name.empty()) {
                name = "player";
            }
            name.resize(std::min<size_t>(name.size(), 24));
            return name;
        }

        std::string Stamp() {
            const std::time_t now = std::time(nullptr);
            std::tm local {};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char stamp[32];
            std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
            return stamp;
        }

        struct FileInfo {
            fs::path path;
            uintmax_t size = 0;
            fs::file_time_type written;
        };

        // The folder's recordings, newest first.
        std::vector<FileInfo> ListFiles() {
            std::vector<FileInfo> files;
            std::error_code error;
            for (const auto &entry : fs::directory_iterator(kFolder, error)) {
                if (entry.path().extension() != ".rec" || !entry.is_regular_file(error)) {
                    continue;
                }
                FileInfo info;
                info.path    = entry.path();
                info.size    = entry.file_size(error);
                info.written = entry.last_write_time(error);
                files.push_back(std::move(info));
            }
            std::sort(files.begin(), files.end(), [](const FileInfo &a, const FileInfo &b) {
                return a.written != b.written ? a.written > b.written : a.path.filename() > b.path.filename();
            });
            return files;
        }

        // Writer thread: the newest kKeepFiles, under kMaxTotalBytes; files being written are kept.
        void Prune(const std::map<std::string, std::FILE *> &open) {
            uintmax_t total = 0;
            size_t kept     = 0;
            for (const auto &file : ListFiles()) {
                const bool isOpen = open.count(file.path.string()) != 0;
                if (isOpen || (kept < kKeepFiles && total + file.size <= kMaxTotalBytes)) {
                    ++kept;
                    total += file.size;
                    continue;
                }
                std::error_code error;
                if (fs::remove(file.path, error)) {
                    Log()->info("Recording removed (keeping {} files, < 2 GB): {} ({} bytes)", kKeepFiles, file.path.string(), file.size);
                }
            }
        }

        RecordingService::LoadedRecording LoadFile(const fs::path &path) {
            RecordingService::LoadedRecording loaded;
            loaded.file = path.filename().string();
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                loaded.error = "cannot open " + loaded.file;
                return loaded;
            }
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const char *p = bytes.data(), *end = p + bytes.size();
            char magic[4] {};
            uint16_t version = 0, lookSize = 0, weaponSize = 0, mountSize = 0, nameLength = 0;
            int64_t startMs   = 0;
            uint64_t playerId = 0;
            if (!Get(p, end, magic) || std::memcmp(magic, "AMPR", 4) != 0 || !Get(p, end, version) || !Get(p, end, lookSize) || !Get(p, end, weaponSize)
                || !Get(p, end, mountSize) || !Get(p, end, startMs) || !Get(p, end, playerId) || !Get(p, end, nameLength)
                || static_cast<size_t>(end - p) < nameLength) {
                loaded.error = loaded.file + " is not a recording";
                return loaded;
            }
            constexpr size_t kLegacyLookSize = sizeof(PlayerLook) - (PlayerLook::kMaxItems - PlayerLook::kLegacyMaxItems) * 16;
            if (version != kVersion || (lookSize != sizeof(PlayerLook) && lookSize != kLegacyLookSize) || weaponSize != sizeof(PlayerWeapon) || mountSize != sizeof(PlayerMount)) {
                loaded.error = loaded.file + " was recorded by another server version";
                return loaded;
            }
            loaded.nickname.assign(p, nameLength);
            p += nameLength;
            // A file still being written may end inside a record: that one is left out.
            for (;;) {
                uint8_t type  = 0;
                uint32_t time = 0, size = 0;
                const char *at = p;
                if (!Get(p, end, type) || !Get(p, end, time) || !Get(p, end, size) || static_cast<size_t>(end - p) < size) {
                    p = at;
                    break;
                }
                RecordingService::Record record;
                record.time = time / 1000.0;
                record.type = type;
                record.payload.assign(p, size);
                p += size;
                loaded.records.push_back(std::move(record));
            }
            // Packet-thread records are queued and written a tick late: by time again.
            std::stable_sort(loaded.records.begin(), loaded.records.end(), [](const auto &a, const auto &b) {
                return a.time < b.time;
            });
            return loaded;
        }

        void Translate(float *xyz, const glm::vec3 &offset) {
            xyz[0] += offset.x;
            xyz[1] += offset.y;
            xyz[2] += offset.z;
        }
    } // namespace

    RecordingService::RecordingService(Framework::Integrations::Server::Instance &server, Say say): _server(server), _say(std::move(say)) {
        _writer = std::thread([this]() {
            WriterLoop();
        });
    }

    RecordingService::~RecordingService() {
        Reset();
        {
            std::lock_guard lock(_writerMutex);
            _writerStop = true;
        }
        _writerWake.notify_all();
        if (_writer.joinable()) {
            _writer.join();
        }
    }

    void RecordingService::Reset() {
        for (auto &replay : _replays) {
            RemoveReplay(replay, "server reset");
        }
        _replays.clear();
        for (auto &[id, recorder] : _recorders) {
            CloseRecorder(recorder);
        }
        _recorders.clear();
        std::lock_guard lock(_eventsMutex);
        _events.clear();
    }

    void RecordingService::Update() {
        const double now = Seconds();
        UpdateRecorders(now);
        if (now - _lastFlush >= kFlushSeconds) {
            _lastFlush = now;
            FlushRecorders();
        }
        UpdateReplays(now);
    }

    // ---------------------------------------------------------------------------------------------
    // Recording

    void RecordingService::Queue(uint64_t playerId, uint8_t type, std::string payload) {
        const double at = Seconds();
        std::lock_guard lock(_eventsMutex);
        _events.push_back({playerId, at, type, std::move(payload)});
    }

    void RecordingService::NotifyAnimationState(uint64_t playerId, uint8_t part, const std::string &data) {
        std::string payload;
        payload.reserve(data.size() + 1);
        payload.push_back(static_cast<char>(part));
        payload.append(data);
        Queue(playerId, AnimationState, std::move(payload));
    }

    void RecordingService::NotifyMovement(uint64_t playerId, const Shared::Entities::MovementSample &sample, uint64_t takenAtMs) {
        // u8 version 4, u8 kind, u32 time (ms), packed block (code/client guest_movement.cpp).
        std::string data;
        data.reserve(6 + sample.size);
        data.push_back(static_cast<char>(4));
        data.push_back(static_cast<char>(sample.kind));
        const uint32_t taken = static_cast<uint32_t>(takenAtMs);
        data.append(reinterpret_cast<const char *>(&taken), sizeof(taken));
        data.append(reinterpret_cast<const char *>(sample.packed.data()), sample.size);
        NotifyAnimationState(playerId, 2, data);
    }

    void RecordingService::NotifyShots(uint64_t playerId, const std::string &entries) {
        Queue(playerId, Shots, entries);
    }

    void RecordingService::NotifyArrows(uint64_t playerId, const std::string &entries) {
        Queue(playerId, Arrows, entries);
    }

    void RecordingService::UpdateRecorders(double now) {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        struct Seen {
            uint64_t id;
            std::string nickname;
            PoseState pose;
            PlayerLook look;
            PlayerWeapon weapon;
            PlayerMount mount;
        };
        std::vector<Seen> seen;
        replication->GetWorld().ForEachRead<PlayerEntity>([&](Framework::Networking::Replication::ConstRef<PlayerEntity> &player) {
            if (player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
                return; // bots and replays
            }
            Seen s;
            s.id                 = player.Id();
            s.nickname           = player->nickname;
            s.pose.position      = player->position;
            s.pose.velocity      = player->velocity;
            s.pose.rotation      = player->rotation;
            s.pose.crouched      = player->crouched;
            s.pose.airType       = player->airType;
            s.pose.traversal     = player->traversal;
            s.pose.charged       = player->charged;
            s.pose.jumps         = player->jumps;
            s.pose.health        = player->health;
            s.pose.maxHealth     = player->maxHealth;
            s.look               = player->look;
            s.weapon             = player->weapon;
            s.mount              = player->mount;
            seen.push_back(std::move(s));
        });

        // Gone: their recording ends.
        for (auto it = _recorders.begin(); it != _recorders.end();) {
            const bool present = std::any_of(seen.begin(), seen.end(), [&](const Seen &s) {
                return s.id == it->first;
            });
            if (present) {
                ++it;
                continue;
            }
            CloseRecorder(it->second);
            it = _recorders.erase(it);
        }
        // New: one starts.
        for (const auto &s : seen) {
            if (!_recorders.count(s.id)) {
                OpenRecorder(s.id, s.nickname, now);
            }
        }

        // What the packet thread relayed since the last tick.
        std::vector<Event> events;
        {
            std::lock_guard lock(_eventsMutex);
            events.swap(_events);
        }
        for (const auto &event : events) {
            if (const auto it = _recorders.find(event.playerId); it != _recorders.end()) {
                Append(it->second, event.at, event.type, event.payload.data(), event.payload.size());
            }
        }

        // The entity's state, where it changed.
        for (const auto &s : seen) {
            auto &recorder = _recorders[s.id];
            if (!recorder.havePose || !(recorder.pose == s.pose)) {
                recorder.havePose = true;
                recorder.pose     = s.pose;
                const auto pose   = EncodePose(s.pose);
                Append(recorder, now, Pose, pose.data(), pose.size());
            }
            if (!recorder.haveLook || !(recorder.look == s.look)) {
                recorder.haveLook = true;
                recorder.look     = s.look;
                Append(recorder, now, Look, &s.look, sizeof(s.look));
            }
            if (!recorder.haveWeapon || !(recorder.weapon == s.weapon)) {
                recorder.haveWeapon = true;
                recorder.weapon     = s.weapon;
                Append(recorder, now, Weapon, &s.weapon, sizeof(s.weapon));
            }
            if (!recorder.haveMount || !(recorder.mount == s.mount)) {
                recorder.haveMount = true;
                recorder.mount     = s.mount;
                Append(recorder, now, Mount, &s.mount, sizeof(s.mount));
            }
        }
    }

    void RecordingService::OpenRecorder(uint64_t id, const std::string &nickname, double now) {
        Recorder recorder;
        recorder.nickname  = nickname;
        recorder.startedAt = now;
        const std::string base = (fs::path(kFolder) / (SafeName(nickname) + "_" + Stamp())).string();
        recorder.path          = base + ".rec";
        for (int n = 2; _usedPaths.count(recorder.path); ++n) {
            recorder.path = base + "-" + std::to_string(n) + ".rec";
        }
        _usedPaths.insert(recorder.path);

        std::string header;
        header.append("AMPR", 4);
        Put(header, kVersion);
        Put(header, static_cast<uint16_t>(sizeof(PlayerLook)));
        Put(header, static_cast<uint16_t>(sizeof(PlayerWeapon)));
        Put(header, static_cast<uint16_t>(sizeof(PlayerMount)));
        Put(header, static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()));
        Put(header, id);
        const auto nameLength = static_cast<uint16_t>(std::min<size_t>(nickname.size(), 0xFFFF));
        Put(header, nameLength);
        header.append(nickname.data(), nameLength);
        recorder.pending = std::move(header);
        recorder.bytes   = recorder.pending.size();

        Write({WriteJob::Open, recorder.path, {}, nickname});
        Log()->info("Recording {} to {}", nickname, recorder.path);
        _recorders[id] = std::move(recorder);
    }

    void RecordingService::CloseRecorder(Recorder &recorder) {
        if (recorder.path.empty()) {
            return;
        }
        if (!recorder.pending.empty()) {
            Write({WriteJob::Append, recorder.path, std::move(recorder.pending), recorder.nickname});
            recorder.pending.clear();
        }
        Write({WriteJob::Close, recorder.path, {}, recorder.nickname});
        recorder.path.clear();
    }

    void RecordingService::Append(Recorder &recorder, double at, uint8_t type, const void *data, size_t size) {
        if (recorder.capped || recorder.path.empty()) {
            return;
        }
        const size_t length = 9 + size;
        if (recorder.bytes + length > kMaxFileBytes) {
            recorder.capped = true;
            Log()->warn("Recording of {} reached {} bytes: no longer written ({})", recorder.nickname, recorder.bytes, recorder.path);
            CloseRecorder(recorder);
            return;
        }
        const auto ms = static_cast<uint32_t>(std::max(0.0, at - recorder.startedAt) * 1000.0);
        Put(recorder.pending, type);
        Put(recorder.pending, ms);
        Put(recorder.pending, static_cast<uint32_t>(size));
        recorder.pending.append(static_cast<const char *>(data), size);
        recorder.bytes += length;
    }

    void RecordingService::FlushRecorders() {
        for (auto &[id, recorder] : _recorders) {
            if (!recorder.pending.empty() && !recorder.path.empty()) {
                Write({WriteJob::Append, recorder.path, std::move(recorder.pending), recorder.nickname});
                recorder.pending.clear();
            }
        }
    }

    std::vector<std::string> RecordingService::OpenPaths() const {
        std::vector<std::string> paths;
        for (const auto &[id, recorder] : _recorders) {
            if (!recorder.path.empty()) {
                paths.push_back(recorder.path);
            }
        }
        return paths;
    }

    // ---------------------------------------------------------------------------------------------
    // Writer thread

    void RecordingService::Write(WriteJob job) {
        {
            std::lock_guard lock(_writerMutex);
            _writeJobs.push_back(std::move(job));
        }
        _writerWake.notify_one();
    }

    void RecordingService::WriterLoop() {
        std::map<std::string, std::FILE *> open;
        double lastPrune = Seconds();
        for (;;) {
            std::vector<WriteJob> jobs;
            {
                std::unique_lock lock(_writerMutex);
                _writerWake.wait(lock, [this]() {
                    return _writerStop || !_writeJobs.empty();
                });
                if (_writeJobs.empty() && _writerStop) {
                    break;
                }
                jobs.swap(_writeJobs);
            }
            bool prune = false;
            for (auto &job : jobs) {
                switch (job.kind) {
                case WriteJob::Open: {
                    std::error_code error;
                    fs::create_directories(kFolder, error);
                    std::FILE *file = std::fopen(job.path.c_str(), "wb");
                    if (!file) {
                        Log()->error("Cannot create {}: recording of {} lost", job.path, job.nickname);
                        break;
                    }
                    open[job.path] = file;
                    prune          = true;
                    break;
                }
                case WriteJob::Append: {
                    const auto it = open.find(job.path);
                    if (it != open.end()) {
                        std::fwrite(job.bytes.data(), 1, job.bytes.size(), it->second);
                        std::fflush(it->second);
                    }
                    break;
                }
                case WriteJob::Close: {
                    const auto it = open.find(job.path);
                    if (it == open.end()) {
                        break;
                    }
                    std::fclose(it->second);
                    open.erase(it);
                    std::error_code error;
                    const auto size = fs::file_size(job.path, error);
                    Log()->info("Recording of {} stopped: {} ({} bytes)", job.nickname, job.path, error ? 0 : size);
                    prune = true;
                    break;
                }
                }
            }
            if (prune || Seconds() - lastPrune > 60.0) {
                lastPrune = Seconds();
                Prune(open);
            }
        }
        for (auto &[path, file] : open) {
            std::fclose(file);
        }
    }

    // ---------------------------------------------------------------------------------------------
    // Replay

    bool RecordingService::IsReplay(uint64_t entityId) const {
        std::lock_guard lock(_replayIdsMutex);
        return _replayIds.count(entityId) != 0;
    }

    void RecordingService::StartReplay(uint64_t senderId, std::shared_ptr<const LoadedRecording> recording, bool loop, bool here) {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        auto &world = replication->GetWorld();
        Replay replay;
        replay.recording = recording;
        replay.loop      = loop;
        // Starts at the first pose in the world; what was before it is the state it starts with.
        const auto &records = recording->records;
        size_t first        = records.size();
        for (size_t i = 0; i < records.size(); ++i) {
            PoseState pose;
            if (records[i].type == Pose && DecodePose(records[i].payload, pose) && pose.position != glm::vec3(0.0f)) {
                first = i;
                break;
            }
        }
        if (first == records.size()) {
            _say(fmt::format("{} has no pose in the world.", recording->file));
            return;
        }
        for (size_t i = 0; i < first; ++i) {
            const auto &record = records[i];
            if (record.type == Look) {
                PlayerLook::FromBytes(record.payload.data(), record.payload.size(), replay.look);
            }
            else if (record.type == Weapon) {
                DecodeRaw(record.payload, replay.weapon);
            }
            else if (record.type == Mount) {
                DecodeRaw(record.payload, replay.mount);
            }
        }
        // The pose is applied by the first update (cursor = first).
        PoseState firstPose;
        DecodePose(records[first].payload, firstPose);
        replay.start  = first;
        replay.cursor = first;
        replay.t0     = records[first].time;

        std::optional<std::pair<glm::vec3, glm::quat>> anchor;
        if (const auto player = world.Read<PlayerEntity>(senderId)) {
            anchor = std::make_pair(player->position, player->rotation);
        }
        else {
            // From the server console (no sender): beside the first real player that has a position.
            world.ForEachRead<PlayerEntity>([&](Framework::Networking::Replication::ConstRef<PlayerEntity> &player) {
                if (player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                    anchor = std::make_pair(player->position, player->rotation);
                    return Framework::Networking::Replication::Walk::Stop;
                }
                return Framework::Networking::Replication::Walk::Continue;
            });
        }
        if (here) {
            if (!anchor) {
                _say("rec play ... here: no player to place it beside.");
                return;
            }
            replay.translate = true;
            replay.offset    = anchor->first + anchor->second * glm::vec3(kHereSide, 0.0f, 0.0f) - firstPose.position;
        }
        replay.pose = firstPose;

        {
            auto entity = world.Create<PlayerEntity>();
            if (!entity) {
                _say("Could not create the replay's avatar.");
                return;
            }
            replay.entityId          = entity.Id();
            entity->nickname         = "Replay";
            entity->streaming.range  = PlayerEntity::kStreamRange;
            entity->position         = firstPose.position + replay.offset;
            entity->rotation         = firstPose.rotation;
            entity->health           = firstPose.health;
            entity->maxHealth        = firstPose.maxHealth;
            entity->look             = replay.look;
            entity->weapon           = replay.weapon;
            entity->mount            = replay.mount;
        }
        {
            std::lock_guard lock(_replayIdsMutex);
            _replayIds.insert(replay.entityId);
        }
        replay.startedAt = Seconds();

        const double length = records.back().time - replay.t0;
        const glm::vec3 at  = firstPose.position + replay.offset;
        std::string where   = fmt::format("at {:.0f} {:.0f} {:.0f}", at.x, at.y, at.z);
        if (anchor && !here) {
            const float distance = glm::length(at - anchor->first);
            if (distance > PlayerEntity::kStreamRange) {
                where += fmt::format(", {:.0f} m from you: add 'here' to see it", distance);
            }
        }
        Log()->info("Replay {} started: {} of {} ({:.1f} s, {} records){}{}, {}", replay.entityId, recording->file, recording->nickname, length, records.size() - first,
            loop ? ", looped" : "", here ? ", beside the anchor" : "", where);
        _say(fmt::format("Replaying {} ({}, {:.0f} s{}) {}.", recording->file, recording->nickname, length, loop ? ", looped" : "", where));
        _replays.push_back(std::move(replay));
    }

    void RecordingService::UpdateReplays(double now) {
        auto *replication = Replication(_server);
        auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!replication || !net) {
            return;
        }
        auto &world = replication->GetWorld();
        for (auto &replay : _replays) {
            const auto &records = replay.recording->records;
            const double t      = now - replay.startedAt + replay.t0;
            bool poseChanged = false, lookChanged = false, weaponChanged = false, mountChanged = false;
            std::vector<const Record *> messages;
            for (; replay.cursor < records.size() && records[replay.cursor].time <= t; ++replay.cursor) {
                const auto &record = records[replay.cursor];
                switch (record.type) {
                case Pose: poseChanged |= DecodePose(record.payload, replay.pose); break;
                case Look: lookChanged |= PlayerLook::FromBytes(record.payload.data(), record.payload.size(), replay.look); break;
                case Weapon: weaponChanged |= DecodeRaw(record.payload, replay.weapon); break;
                case Mount: mountChanged |= DecodeRaw(record.payload, replay.mount); break;
                case AnimationState:
                case Shots:
                case Arrows: messages.push_back(&record); break;
                default: break;
                }
            }
            if (poseChanged || lookChanged || weaponChanged || mountChanged) {
                auto entity = world.Write<PlayerEntity>(replay.entityId);
                if (!entity) {
                    entity.Reset();
                    RemoveReplay(replay, "its avatar is gone");
                    continue;
                }
                if (poseChanged) {
                    entity->position  = replay.pose.position + replay.offset;
                    entity->velocity  = replay.pose.velocity;
                    entity->rotation  = replay.pose.rotation;
                    entity->crouched  = replay.pose.crouched;
                    entity->airType   = replay.pose.airType;
                    entity->traversal = replay.pose.traversal;
                    entity->charged   = replay.pose.charged;
                    entity->jumps     = replay.pose.jumps;
                    entity->health    = replay.pose.health;
                    entity->maxHealth = replay.pose.maxHealth;
                }
                if (lookChanged) {
                    entity->look = replay.look;
                }
                if (weaponChanged) {
                    entity->weapon = replay.weapon;
                }
                if (mountChanged) {
                    PlayerMount mount = replay.mount;
                    if (replay.translate && mount.mounted) {
                        Translate(mount.position, replay.offset);
                        if (mount.ridingKnown) {
                            Translate(&mount.riding[16], replay.offset); // the mount matrix's translation row (rs+0xC0)
                        }
                    }
                    entity->mount = mount;
                }
            }
            // The messages as the player's game sent them, from this avatar.
            for (const auto *record : messages) {
                if (record->type == AnimationState && !record->payload.empty()) {
                    Shared::RPC::AnimationState message;
                    message.playerId = replay.entityId;
                    message.part     = static_cast<uint8_t>(record->payload[0]);
                    message.data     = record->payload.substr(1);
                    _relay.Relay(message);
                }
                else if (record->type == Shots) {
                    Shared::RPC::Shots message;
                    message.playerId = replay.entityId;
                    message.entries  = record->payload;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID,
                        Framework::Networking::Channel::Presentation);
                }
                else if (record->type == Arrows) {
                    Shared::RPC::Arrows message;
                    message.playerId = replay.entityId;
                    message.entries  = record->payload;
                    if (replay.translate) {
                        for (size_t at = 0; at + kArrowRecordSize <= message.entries.size(); at += kArrowRecordSize) {
                            float position[3];
                            std::memcpy(position, message.entries.data() + at + kArrowLaunchPosition, sizeof(position));
                            Translate(position, replay.offset);
                            std::memcpy(message.entries.data() + at + kArrowLaunchPosition, position, sizeof(position));
                        }
                    }
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID,
                        Framework::Networking::Channel::Presentation);
                }
            }
            if (replay.cursor >= records.size()) {
                if (replay.loop) {
                    replay.cursor    = replay.start;
                    replay.startedAt = now;
                    Log()->info("Replay {} of {}: looping", replay.entityId, replay.recording->file);
                }
                else {
                    RemoveReplay(replay, "finished");
                }
            }
        }
        _replays.erase(std::remove_if(_replays.begin(), _replays.end(), [](const Replay &replay) {
            return replay.entityId == 0;
        }), _replays.end());
    }

    void RecordingService::RemoveReplay(Replay &replay, const char *why) {
        if (!replay.entityId) {
            return;
        }
        if (auto *replication = Replication(_server)) {
            replication->GetWorld().Destroy(replay.entityId);
        }
        {
            std::lock_guard lock(_replayIdsMutex);
            _replayIds.erase(replay.entityId);
        }
        Log()->info("Replay {} stopped ({}): {}", replay.entityId, why, replay.recording->file);
        if (std::string(why) == "finished") {
            _say(fmt::format("Replay of {} finished.", replay.recording->file));
        }
        replay.entityId = 0;
    }

    // ---------------------------------------------------------------------------------------------
    // Commands

    void RecordingService::HandleCommand(uint64_t senderId, const std::vector<std::string> &args) {
        const std::string what = args.empty() ? "" : args[0];
        auto *scheduler        = Framework::CoreModules::GetTaskScheduler();
        const std::weak_ptr<bool> alive = _alive;

        if (what == "list") {
            if (!scheduler) {
                return;
            }
            scheduler->Compute(
                [open = OpenPaths()]() {
                    std::vector<std::string> lines;
                    for (const auto &file : ListFiles()) {
                        const bool isOpen = std::find(open.begin(), open.end(), file.path.string()) != open.end();
                        lines.push_back(fmt::format("{} {:.1f} MB{}", file.path.filename().string(), file.size / 1048576.0, isOpen ? " (recording)" : ""));
                    }
                    return lines;
                },
                [this, alive](std::vector<std::string> lines) {
                    if (alive.expired()) {
                        return;
                    }
                    if (lines.empty()) {
                        _say("No recordings yet.");
                        return;
                    }
                    _say(fmt::format("{} recordings, newest first:", lines.size()));
                    for (size_t i = 0; i < lines.size() && i < 15; ++i) {
                        _say(lines[i]);
                    }
                });
            return;
        }
        if (what == "play") {
            if (args.size() < 2 || !scheduler) {
                _say("rec play <file|latest> [nickname] [loop] [here]");
                return;
            }
            bool loop = false, here = false;
            std::string nickname;
            for (size_t i = 2; i < args.size(); ++i) {
                if (args[i] == "loop") {
                    loop = true;
                }
                else if (args[i] == "here") {
                    here = true;
                }
                else {
                    nickname = args[i];
                }
            }
            scheduler->Compute(
                [which = args[1], nickname, open = OpenPaths()]() {
                    fs::path path;
                    if (which == "latest") {
                        // The newest finished one of that player (any player), else the one being written.
                        const std::string prefix = nickname.empty() ? "" : SafeName(nickname) + "_";
                        fs::path openCandidate;
                        for (const auto &file : ListFiles()) {
                            const std::string name = file.path.filename().string();
                            if (!prefix.empty() && name.rfind(prefix, 0) != 0) {
                                continue;
                            }
                            if (std::find(open.begin(), open.end(), file.path.string()) != open.end()) {
                                if (openCandidate.empty()) {
                                    openCandidate = file.path;
                                }
                                continue;
                            }
                            path = file.path;
                            break;
                        }
                        if (path.empty()) {
                            path = openCandidate;
                        }
                        if (path.empty()) {
                            LoadedRecording none;
                            none.error = nickname.empty() ? "No recordings yet." : "No recording of " + nickname + ".";
                            return none;
                        }
                    }
                    else {
                        // A name in the folder, nothing else.
                        std::string name = fs::path(which).filename().string();
                        if (fs::path(name).extension() != ".rec") {
                            name += ".rec";
                        }
                        path = fs::path(kFolder) / name;
                    }
                    return LoadFile(path);
                },
                [this, alive, senderId, loop, here](LoadedRecording loaded) {
                    if (alive.expired()) {
                        return;
                    }
                    if (!loaded.error.empty()) {
                        _say(loaded.error);
                        return;
                    }
                    StartReplay(senderId, std::make_shared<const LoadedRecording>(std::move(loaded)), loop, here);
                });
            return;
        }
        if (what == "stop") {
            if (_replays.empty()) {
                _say("No replay running.");
                return;
            }
            const size_t count = _replays.size();
            for (auto &replay : _replays) {
                RemoveReplay(replay, "rec stop");
            }
            _replays.clear();
            _say(fmt::format("{} replay{} stopped.", count, count == 1 ? "" : "s"));
            return;
        }
        if (what == "split") {
            // Every recording ends here and a new one starts on the next tick.
            size_t count = 0;
            for (auto &[id, recorder] : _recorders) {
                if (!recorder.path.empty()) {
                    CloseRecorder(recorder);
                    ++count;
                }
            }
            _recorders.clear();
            _say(fmt::format("{} recording{} closed; new ones start now.", count, count == 1 ? "" : "s"));
            return;
        }
        _say("/rec list | play <file|latest> [nickname] [loop] [here] | stop | split");
    }
} // namespace AvatarMP::Features::Recording
