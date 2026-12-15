// Every game address the client uses (sdk/patterns.h), game build kGameVersion (shared/constants.h).
// RVAs from 0x140000000. Ported to a new build with tools/re/port.py --registry; the CODE bytes come
// from tools/re/registry_signatures.py. Keep one entry per line (the tools parse them).
// Entries marked "(call site not migrated)" are checked here while their file still holds its own
// constant (files another change is rewriting); move the call site when that change lands.

// --- Teleport (game/teleport.cpp, docs/re/teleport_controller.md) ---
AVATARMP_VTABLE(TeleportController_PlayerVtable, 0x597B820) // the player agent's controller (derived)
AVATARMP_CODE(ReplicationLink_Mark, 0x9D7FD0, "08 51 40 C3 CC CC CC CC CC CC CC CC CC CC CC CC")           // (link, 1): link+0x40 |= 1
AVATARMP_DATA(ServerTimer, 0x99A1590)                       // int64 *: the server thread's timer (ms)
