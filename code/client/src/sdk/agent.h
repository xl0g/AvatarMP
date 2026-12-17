#pragma once

#include "call.h"
#include "character.h"
#include "components.h"
#include "emote.h"
#include "entity.h"
#include "map_reference.h"
#include "mount.h"
#include "movement.h"
#include "npc.h"
#include "replication.h"
#include "teleport.h"
#include "types.h"
#include "visual.h"

namespace AvatarMP::SDK {
    // A character agent. Server agents (`c0`, the in-process server's) and client agents (`r0`
    // replicas, `p0` the local player) share the layout; fields one realm only fills say so.
    // The real size is not known: the class covers the prefix the client uses.
    class C_Agent {
      public:
        static C_Agent *From(uintptr_t address) {
            return reinterpret_cast<C_Agent *>(address);
        }

        // Identity and placement
        C_Entity *GetEntity() const {
            return m_pEntity;
        }
        const Matrix44 &GetMatrix() const {
            return m_matrix;
        }
        const Vec3 &GetPosition() const {
            return m_position;
        }
        const Vec3 &GetAngles() const {
            return m_angles;
        }
        float GetHeading() const {
            return m_angles.x;
        }

        // Components
        C_AgentStatus *GetStatus() const {
            return m_pStatus;
        }
        C_CharacterState *GetCharacterState() const {
            return m_pCharacterState;
        }
        C_CustomizationComponent *GetCustomization() const {
            return m_pCustomization;
        }
        C_Inventory *GetInventory() const {
            return m_pInventory;
        }
        C_AmmoComponent *GetAmmo() const {
            return m_pAmmo;
        }
        C_WeaponsComponent *GetWeapons() const {
            return m_pWeapons;
        }
        C_MountComponent *GetMount() const {
            return m_pMount;
        }
        C_HitboxController *GetHitboxes() const {
            return m_pHitboxes;
        }
        C_AgentController *GetController() const {
            return m_pController;
        }
        C_Faction *GetFaction() const {
            return m_pFaction;
        }
        C_PlayerExtension *GetPlayerExtension() const {
            return m_pPlayerExtension;
        }
        C_Npc *GetNpc() const {
            return m_pNpc;
        }
        C_SkeletonSource *GetSkeletonSource() {
            return &m_skeletonSource;
        }
        C_TeleportController *GetTeleport() const {
            return m_pTeleport;
        }
        C_HealthComponent *GetHealth() const {
            return m_pHealth;
        }
        C_Wallet *GetWallet() const {
            return m_pWallet;
        }
        C_ReplicationRecord *GetReplication() const {
            return m_pReplication;
        }
        C_RenderHolder *GetRenderHolder() const {
            return m_pRenderHolder;
        }
        C_Dresser *GetDresser() const {
            return m_pDresser;
        }
        int32_t GetKind() const {
            return m_nKind;
        }
        const Guid &GetPlayerId() const {
            return m_playerId;
        }
        bool IsLocal() const {
            return m_bLocal != 0;
        }
        C_ObjectHandle *GetMapMarker() const {
            return m_pMapMarker;
        }
        C_ObjectHandle *GetMapWaypoint() const {
            return m_pMapWaypoint;
        }
        C_VisualJob *GetVisualJob() const {
            return m_pVisualJob;
        }
        int32_t GetVisualRequest() const {
            return m_nVisualRequest;
        }
        C_EmoteComponent *GetEmotes() const {
            return m_pEmotes;
        }
        EngineArray<EngineString> &GetLookList() {
            return m_lookList;
        }
        C_ReplicationLink *GetReplicationLink() const {
            return m_pReplicationLink;
        }
        C_BlockReceiver *GetReceiver() const {
            return m_pReceiver;
        }

        // Character
        uint8_t GetMale() const {
            return m_bMale;
        }
        int32_t GetPronoun() const {
            return m_nPronoun;
        }
        void SetAllowFriendlyDamage(uint8_t value) {
            m_bAllowFriendlyDamage = value;
        }
        uint64_t GetGenderTrace9D0() const {
            return m_n9D0;
        }
        uint64_t GetGenderTrace9D8() const {
            return m_n9D8;
        }
        uint8_t GetModelSwapPending() const {
            return m_bModelSwapPending;
        }
        // Client: what the replica shows (written together).
        void SetVisibility(bool visible) {
            m_fC4C         = -1.0f;
            m_bVisible     = visible ? 1 : 0;
            m_bVisibleSet  = 1;
        }

        // Virtuals
        // vf+0x108: the world the agent is in.
        uintptr_t GetWorld() {
            const uintptr_t function = VirtualAt(this, 0x108);
            return function ? Call<uintptr_t(uintptr_t)>(function, AddressOf(this)) : 0;
        }
        // vf+0x190: places the agent (pos, heading, style); the client agent's teleport apply.
        static constexpr size_t kPlaceSlot = 0x190;
        // vf+0x2A0: the nav type its nav queries take.
        uint64_t GetNavType() {
            return Call<uint64_t(uintptr_t)>(VirtualAt(this, 0x2A0), AddressOf(this));
        }

      private:
        void *m_pVftable;                                // 0x00 - 0x08
        std::byte m_opaque0008[0x20];                    // 0x08 - 0x28
        C_Entity *m_pEntity;                             // 0x28 - 0x30
        std::byte m_opaque0030[0x10];                    // 0x30 - 0x40
        Matrix44 m_matrix;                               // 0x40 - 0x80 the entity matrix
        std::byte m_opaque0080[0x14];                    // 0x80 - 0x94
        Vec3 m_position;                                 // 0x94 - 0xA0
        Vec3 m_angles;                                   // 0xA0 - 0xAC x = heading (radians)
        std::byte m_opaque00AC[0xF4];                    // 0xAC - 0x1A0
        C_AgentStatus *m_pStatus;                        // 0x1A0 - 0x1A8
        C_CharacterState *m_pCharacterState;             // 0x1A8 - 0x1B0
        std::byte m_opaque01B0[0x48];                    // 0x1B0 - 0x1F8
        C_CustomizationComponent *m_pCustomization;      // 0x1F8 - 0x200 client
        std::byte m_opaque0200[0x4];                     // 0x200 - 0x204 (+0x200 character type)
        uint8_t m_bMale;                                 // 0x204 - 0x205
        std::byte m_opaque0205[0x3];                     // 0x205 - 0x208
        int32_t m_nPronoun;                              // 0x208 - 0x20C
        std::byte m_opaque020C[0x4];                     // 0x20C - 0x210
        C_Inventory *m_pInventory;                       // 0x210 - 0x218
        std::byte m_opaque0218[0x30];                    // 0x218 - 0x248
        C_AmmoComponent *m_pAmmo;                        // 0x248 - 0x250
        C_WeaponsComponent *m_pWeapons;                  // 0x250 - 0x258
        std::byte m_opaque0258[0x20];                    // 0x258 - 0x278
        C_MountComponent *m_pMount;                      // 0x278 - 0x280
        std::byte m_opaque0280[0x100];                   // 0x280 - 0x380
        C_HitboxController *m_pHitboxes;                 // 0x380 - 0x388
        C_AgentController *m_pController;                // 0x388 - 0x390
        std::byte m_opaque0390[0xF8];                    // 0x390 - 0x488
        C_Faction *m_pFaction;                           // 0x488 - 0x490
        std::byte m_opaque0490[0x49];                    // 0x490 - 0x4D9
        uint8_t m_bAllowFriendlyDamage;                  // 0x4D9 - 0x4DA
        std::byte m_opaque04DA[0x3A];                    // 0x4DA - 0x514
        int32_t m_nKind;                                 // 0x514 - 0x518 client: 2 player, 1 NPC
        std::byte m_opaque0518[0x30];                    // 0x518 - 0x548
        Guid m_playerId;                                 // 0x548 - 0x558 client: player id (map references)
        std::byte m_opaque0558[0x130];                   // 0x558 - 0x688
        C_PlayerExtension *m_pPlayerExtension;           // 0x688 - 0x690
        C_Npc *m_pNpc;                                   // 0x690 - 0x698 server
        std::byte m_opaque0698[0x10];                    // 0x698 - 0x6A8
        C_TeleportController *m_pTeleport;               // 0x6A8 - 0x6B0
        std::byte m_opaque06B0[0x40];                    // 0x6B0 - 0x6F0
        C_HealthComponent *m_pHealth;                    // 0x6F0 - 0x6F8
        std::byte m_opaque06F8[0x40];                    // 0x6F8 - 0x738
        C_Wallet *m_pWallet;                             // 0x738 - 0x740
        std::byte m_opaque0740[0x68];                    // 0x740 - 0x7A8
        C_ReplicationRecord *m_pReplication;             // 0x7A8 - 0x7B0
        std::byte m_opaque07B0[0xA0];                    // 0x7B0 - 0x850
        C_SkeletonSource m_skeletonSource;               // 0x850 - 0x858
        std::byte m_opaque0858[0x178];                   // 0x858 - 0x9D0
        uint64_t m_n9D0;                                 // 0x9D0 - 0x9D8 TODO: meaning (traced by the gender swap)
        uint64_t m_n9D8;                                 // 0x9D8 - 0x9E0 TODO: meaning (traced by the gender swap)
        C_RenderHolder *m_pRenderHolder;                 // 0x9E0 - 0x9E8
        std::byte m_opaque09E8[0x98];                    // 0x9E8 - 0xA80
        C_VisualJob *m_pVisualJob;                       // 0xA80 - 0xA88 client: the visual rebuild in flight (docs/re/visual_swap.md)
        C_Dresser *m_pDresser;                           // 0xA88 - 0xA90 client
        std::byte m_opaque0A90[0x58];                    // 0xA90 - 0xAE8
        EngineArray<EngineString> m_lookList;            // 0xAE8 - 0xAF8 modular look graph names
        std::byte m_opaque0AF8[0x50];                    // 0xAF8 - 0xB48
        C_ReplicationLink *m_pReplicationLink;           // 0xB48 - 0xB50
        std::byte m_opaque0B50[0x18];                    // 0xB50 - 0xB68
        C_ObjectHandle *m_pMapMarker;                    // 0xB68 - 0xB70 client: its "Player" map reference
        C_ObjectHandle *m_pMapDeathMarker;               // 0xB70 - 0xB78 client
        C_ObjectHandle *m_pMapWaypoint;                  // 0xB78 - 0xB80 client
        std::byte m_opaque0B80[0x48];                    // 0xB80 - 0xBC8
        C_BlockReceiver *m_pReceiver;                    // 0xBC8 - 0xBD0 client
        std::byte m_opaque0BD0[0x7C];                    // 0xBD0 - 0xC4C
        float m_fC4C;                                    // 0xC4C - 0xC50 client TODO: meaning (-1 with the visibility flags)
        std::byte m_opaque0C50[0x99];                    // 0xC50 - 0xCE9
        uint8_t m_bLocal;                                // 0xCE9 - 0xCEA client: the local player
        uint8_t m_bModelSwapPending;                     // 0xCEA - 0xCEB
        std::byte m_opaque0CEB[0x1];                     // 0xCEB - 0xCEC
        uint8_t m_bVisible;                              // 0xCEC - 0xCED client
        uint8_t m_bVisibleSet;                           // 0xCED - 0xCEE client
        std::byte m_opaque0CEE[0x96];                    // 0xCEE - 0xD84
        int32_t m_nVisualRequest;                        // 0xD84 - 0xD88 client: 1 parts changed, 2 full rebuild
        std::byte m_opaque0D88[0xE0];                    // 0xD88 - 0xE68
        C_EmoteComponent *m_pEmotes;                     // 0xE68 - 0xE70 player agents (docs/re/emotes.md 2)

        static void AssertLayout() {
            static_assert(offsetof(C_Agent, m_pEntity) == 0x28);
            static_assert(offsetof(C_Agent, m_matrix) == 0x40);
            static_assert(offsetof(C_Agent, m_position) == 0x94);
            static_assert(offsetof(C_Agent, m_angles) == 0xA0);
            static_assert(offsetof(C_Agent, m_pStatus) == 0x1A0);
            static_assert(offsetof(C_Agent, m_pCharacterState) == 0x1A8);
            static_assert(offsetof(C_Agent, m_pCustomization) == 0x1F8);
            static_assert(offsetof(C_Agent, m_bMale) == 0x204);
            static_assert(offsetof(C_Agent, m_nPronoun) == 0x208);
            static_assert(offsetof(C_Agent, m_pInventory) == 0x210);
            static_assert(offsetof(C_Agent, m_pAmmo) == 0x248);
            static_assert(offsetof(C_Agent, m_pWeapons) == 0x250);
            static_assert(offsetof(C_Agent, m_pMount) == 0x278);
            static_assert(offsetof(C_Agent, m_pHitboxes) == 0x380);
            static_assert(offsetof(C_Agent, m_pController) == 0x388);
            static_assert(offsetof(C_Agent, m_pFaction) == 0x488);
            static_assert(offsetof(C_Agent, m_bAllowFriendlyDamage) == 0x4D9);
            static_assert(offsetof(C_Agent, m_pPlayerExtension) == 0x688);
            static_assert(offsetof(C_Agent, m_pNpc) == 0x690);
            static_assert(offsetof(C_Agent, m_pTeleport) == 0x6A8);
            static_assert(offsetof(C_Agent, m_pHealth) == 0x6F0);
            static_assert(offsetof(C_Agent, m_pWallet) == 0x738);
            static_assert(offsetof(C_Agent, m_pReplication) == 0x7A8);
            static_assert(offsetof(C_Agent, m_skeletonSource) == 0x850);
            static_assert(offsetof(C_Agent, m_n9D0) == 0x9D0);
            static_assert(offsetof(C_Agent, m_pRenderHolder) == 0x9E0);
            static_assert(offsetof(C_Agent, m_pDresser) == 0xA88);
            static_assert(offsetof(C_Agent, m_lookList) == 0xAE8);
            static_assert(offsetof(C_Agent, m_pReplicationLink) == 0xB48);
            static_assert(offsetof(C_Agent, m_pReceiver) == 0xBC8);
            static_assert(offsetof(C_Agent, m_fC4C) == 0xC4C);
            static_assert(offsetof(C_Agent, m_bModelSwapPending) == 0xCEA);
            static_assert(offsetof(C_Agent, m_bVisible) == 0xCEC);
            static_assert(offsetof(C_Agent, m_bVisibleSet) == 0xCED);
            static_assert(offsetof(C_Agent, m_nKind) == 0x514);
            static_assert(offsetof(C_Agent, m_playerId) == 0x548);
            static_assert(offsetof(C_Agent, m_pVisualJob) == 0xA80);
            static_assert(offsetof(C_Agent, m_pMapMarker) == 0xB68);
            static_assert(offsetof(C_Agent, m_pMapWaypoint) == 0xB78);
            static_assert(offsetof(C_Agent, m_bLocal) == 0xCE9);
            static_assert(offsetof(C_Agent, m_nVisualRequest) == 0xD84);
            static_assert(offsetof(C_Agent, m_pEmotes) == 0xE68);
        }
    };
    static_assert(sizeof(C_Agent) == 0xE70); // the known prefix
} // namespace AvatarMP::SDK
