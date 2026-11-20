#pragma once

namespace AvatarMP::Shared::Entities {
    // Registers the AvatarMP entity types with the Framework, on the client and the server alike and
    // before any connection, so both build replicas of the same types from their wire type id.
    void RegisterEntities();
} // namespace AvatarMP::Shared::Entities
