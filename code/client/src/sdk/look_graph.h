#pragma once

#include "components.h"
#include "types.h"

// The NPC look graphs (docs/re/human_clothes_catalog.md 1.2): node-graph documents an NPC config's
// looks are drawn from, read by path into a tree that holds every graph reachable from the root.
namespace AvatarMP::SDK {
    // One choice of a type-5 node (an outfit slot): a graph drawn as a part, its weight and the
    // criteria it fits (bit masks over the names of docs/re/human_clothes_catalog.md 1.4).
    struct S_LookVariant {
        EngineString path;      // 0x00 - 0x10 a gear graph; empty for a type-9 choice
        Guid uid;               // 0x10 - 0x20 type 9: the material / override picked
        float weight;           // 0x20 - 0x24 percentage
        uint8_t masks[5];       // 0x24 - 0x29 ethnicity, head, hand, persona, NPC class
        std::byte opaque29[0x7]; // 0x29 - 0x30
    };
    static_assert(offsetof(S_LookVariant, weight) == 0x20);
    static_assert(offsetof(S_LookVariant, masks) == 0x24);
    static_assert(sizeof(S_LookVariant) == 0x30);

    class C_LookNode {
      public:
        enum Type : uint8_t { Root = 1, Content = 2, Slot = 5, Link = 6, Choice = 9 };
        int32_t GetId() const {
            return m_nId;
        }
        uint8_t GetType() const {
            return m_nType;
        }
        uint32_t GetVariantCount() const {
            return m_nVariants;
        }
        const S_LookVariant &GetVariant(uint32_t i) const {
            return m_pVariants[i];
        }
        float GetProbability() const {
            return m_fProbability;
        }
        bool UsesCriteria() const {
            return m_bUseCriteria != 0;
        }
        // The node adds +o<id> to the part's key when it picks.
        bool HasEntries() const {
            return m_bHasEntries != 0;
        }

      private:
        int32_t m_nId;                  // 0x00 - 0x04
        uint8_t m_nType;                // 0x04 - 0x05
        std::byte m_opaque0005[0x13];   // 0x05 - 0x18
        S_LookVariant *m_pVariants;     // 0x18 - 0x20
        uint32_t m_nVariants;           // 0x20 - 0x24
        std::byte m_opaque0024[0x4];    // 0x24 - 0x28
        float m_fProbability;           // 0x28 - 0x2C selectionprobability (percent)
        uint8_t m_bUseCriteria;         // 0x2C - 0x2D
        uint8_t m_bHasEntries;          // 0x2D - 0x2E
        std::byte m_opaque002E[0x22];   // 0x2E - 0x50

        static void AssertLayout() {
            static_assert(offsetof(C_LookNode, m_nType) == 0x4);
            static_assert(offsetof(C_LookNode, m_pVariants) == 0x18);
            static_assert(offsetof(C_LookNode, m_nVariants) == 0x20);
            static_assert(offsetof(C_LookNode, m_fProbability) == 0x28);
            static_assert(offsetof(C_LookNode, m_bUseCriteria) == 0x2C);
            static_assert(offsetof(C_LookNode, m_bHasEntries) == 0x2D);
        }
    };
    static_assert(sizeof(C_LookNode) == 0x50);

    // A parsed graph document.
    class C_LookGraph {
      public:
        uint32_t GetNodeCount() const {
            return m_nNodes;
        }
        const C_LookNode &GetNode(uint32_t i) const {
            return m_pNodes[i];
        }

      private:
        void *m_pConnections;      // 0x00 - 0x08 16-byte connections TODO: type
        uint32_t m_nConnections;   // 0x08 - 0x0C
        uint32_t m_nConnectionCap; // 0x0C - 0x10
        C_LookNode *m_pNodes;      // 0x10 - 0x18
        uint32_t m_nNodes;         // 0x18 - 0x1C
        uint32_t m_nNodeCap;       // 0x1C - 0x20

        static void AssertLayout() {
            static_assert(offsetof(C_LookGraph, m_pNodes) == 0x10);
            static_assert(offsetof(C_LookGraph, m_nNodes) == 0x18);
        }
    };
    static_assert(sizeof(C_LookGraph) == 0x20);

    struct S_LookGraphEntry {
        EngineString path;     // 0x00 - 0x10
        C_LookGraph *pGraph;   // 0x10 - 0x18 null: missing or unparsed
    };
    static_assert(sizeof(S_LookGraphEntry) == 0x18);

    // The tree the draw loads graphs into (a local object of 0x1437796D0: init 0x141AC1B80, load
    // 0x141E27020, destroy 0x141AD83B0). Only the graph map is read; the rest is the game's.
    class C_LookTree {
      public:
        uint32_t GetGraphCount() const {
            return m_nGraphs;
        }
        const S_LookGraphEntry &GetGraph(uint32_t i) const {
            return m_pGraphs[i];
        }

      private:
        std::byte m_opaque0000[0x50];  // 0x00 - 0x50 the hair-cap map, ...
        S_LookGraphEntry *m_pGraphs;   // 0x50 - 0x58 path -> graph, then the hash chains
        uint32_t m_nGraphs;            // 0x58 - 0x5C
        std::byte m_opaque005C[0x1A4]; // 0x5C - 0x200 (the game's object is at least 0x68 bytes)

        static void AssertLayout() {
            static_assert(offsetof(C_LookTree, m_pGraphs) == 0x50);
            static_assert(offsetof(C_LookTree, m_nGraphs) == 0x58);
        }
    };
    static_assert(sizeof(C_LookTree) == 0x200);
} // namespace AvatarMP::SDK
