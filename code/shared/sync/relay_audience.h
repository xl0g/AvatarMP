#pragma once

#include <cstddef>
#include <iterator>
#include <unordered_map>
#include <vector>

// Who a player's lossy presentation messages (animation variables, extra state blocks) are relayed
// to: the connections that have that player streamed in (docs/design/sync.md, P1), never the sender.
// The streamed set comes from the replication (ReplicationManager::StreamingPeers, O(connections)
// under the replica manager's lock), so it is cached per sender and asked again every kRefreshMs:
// a viewer that just streamed the player in misses at most that much of its animation, which the
// next full animation message (every 500 ms) repairs. Pure: no Framework, no MafiaNet.
namespace AvatarMP::Shared::Sync {
    // The connections a message from `sender` goes to: those streaming it, but the sender.
    template <typename Peer>
    std::vector<Peer> RelayTargets(const std::vector<Peer> &streaming, const Peer &sender) {
        std::vector<Peer> targets;
        targets.reserve(streaming.size());
        for (const Peer &peer : streaming) {
            if (!(peer == sender)) {
                targets.push_back(peer);
            }
        }
        return targets;
    }

    template <typename Id, typename Peer>
    class RelayAudienceCache {
      public:
        static constexpr double kRefreshMs = 250.0;
        static constexpr double kForgetMs  = 10000.0;

        // Whether the audience of `id` must be asked again at `nowMs`.
        bool Stale(const Id &id, double nowMs) const {
            const auto it = _entries.find(id);
            return it == _entries.end() || nowMs - it->second.at >= kRefreshMs || nowMs < it->second.at;
        }

        void Set(const Id &id, std::vector<Peer> streaming, double nowMs) {
            auto &entry     = _entries[id];
            entry.streaming = std::move(streaming);
            entry.at        = nowMs;
            // Senders gone quiet (left) are dropped now and then.
            if (++_sets % 256 == 0) {
                for (auto it = _entries.begin(); it != _entries.end();) {
                    it = nowMs - it->second.at > kForgetMs ? _entries.erase(it) : std::next(it);
                }
            }
        }

        // The cached targets of a message from `id` sent by `sender` (empty when unknown).
        std::vector<Peer> Targets(const Id &id, const Peer &sender) const {
            const auto it = _entries.find(id);
            return it == _entries.end() ? std::vector<Peer> {} : RelayTargets(it->second.streaming, sender);
        }

        size_t Size() const {
            return _entries.size();
        }

      private:
        struct Entry {
            std::vector<Peer> streaming;
            double at = 0.0;
        };
        std::unordered_map<Id, Entry> _entries;
        size_t _sets = 0;
    };
} // namespace AvatarMP::Shared::Sync
