#include "register_entities.h"

#include "player_entity.h"

#include <networking/replication/entity_registry.h>

namespace AvatarMP::Shared::Entities {
    void RegisterEntities() {
        Framework::Networking::Replication::EntityRegistry::Get().Register<PlayerEntity>(PlayerEntity::kTypeName);
    }
} // namespace AvatarMP::Shared::Entities
