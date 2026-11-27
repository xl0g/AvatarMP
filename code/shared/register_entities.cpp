#include "register_entities.h"

#include "shared/features/player/player_entity.h"
#include "shared/features/world/world_npc_entity.h"
#include "shared/features/world/world_prop_entity.h"

#include <networking/replication/entity_registry.h>

namespace AvatarMP::Shared::Entities {
    void RegisterEntities() {
        Framework::Networking::Replication::EntityRegistry::Get().Register<PlayerEntity>(PlayerEntity::kTypeName);
        Framework::Networking::Replication::EntityRegistry::Get().Register<WorldNpcEntity>(WorldNpcEntity::kTypeName);
        Framework::Networking::Replication::EntityRegistry::Get().Register<WorldPropEntity>(WorldPropEntity::kTypeName);
    }
} // namespace AvatarMP::Shared::Entities
