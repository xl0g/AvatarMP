# Features are globbed: adding one never edits this file (project_architecture.md 2.1).
file(GLOB_RECURSE AVATARMP_CLIENT_FEATURES CONFIGURE_DEPENDS "src/features/*/*.cpp")

set(AVATARMP_CLIENT_FILES
    src/main.cpp
    src/core/application.cpp
    src/core/profile.cpp
    ../shared/register_entities.cpp
    src/core/dump.cpp
    src/core/trace.cpp
    src/core/checks.cpp
    src/core/call_trace.cpp
    src/core/live_console.cpp
    src/core/test_switches.cpp
    src/core/watchdog.cpp
    src/core/hooks/direct_input.cpp
    src/core/hooks/swap_chain.cpp
    src/game/camera.cpp
    src/game/local_player.cpp
    src/game/patterns.cpp
    src/game/appearance.cpp
    src/game/player_clone.cpp
    src/game/puppet_animation.cpp
    src/game/session_guard.cpp
    src/game/session_start.cpp
    src/game/weapons.cpp
    src/game/mounts.cpp
    src/game/native_mount.cpp
    src/game/guest_movement.cpp
    src/game/guest_requests.cpp
    src/game/pvp.cpp
    src/game/human_camera.cpp
    src/game/server_world.cpp
    src/game/state_probe.cpp
    ${AVATARMP_CLIENT_FEATURES}
    ${CMAKE_BINARY_DIR}/avatarmp_version.cpp
)

add_library(AvatarMPClient SHARED ${AVATARMP_CLIENT_FILES})
target_include_directories(AvatarMPClient PRIVATE src)
target_link_libraries(AvatarMPClient Framework::Client d3d12 dxgi dxguid)
target_link_options(AvatarMPClient PRIVATE /SAFESEH:NO /MANIFEST:NO)
# CEF, libnode and the helper executables next to the DLL
fw_stage_runtime(AvatarMPClient CLIENT)
