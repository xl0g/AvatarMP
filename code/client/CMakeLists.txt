# Features are globbed: adding one never edits this file (project_architecture.md 2.1).
file(GLOB_RECURSE AVATARMP_CLIENT_FEATURES CONFIGURE_DEPENDS "src/features/*/*.cpp")

# The game module: everything that reads or drives the game, rebuilt and reloaded while the game
# runs (src/core/game_module.h). It links nothing of the Framework (headers only: a second copy
# of its singletons would split them); it reaches the core through game/bridge/core_services.h.
set(AVATARMP_GAME_FILES
    src/game/bridge/services_shim.cpp
    src/game/keep_store.cpp
    src/core/live_console.cpp
    src/core/test_switches.cpp
    src/game/camera.cpp
    src/game/texture_gpu.cpp
    src/game/local_player.cpp
    src/game/patterns.cpp
    src/sdk/patterns.cpp
    src/game/appearance.cpp
    src/game/player_clone.cpp
    src/game/puppet_animation.cpp
    src/game/weapons.cpp
    src/game/mounts.cpp
    src/game/native_mount.cpp
    src/game/guest_movement.cpp
    src/game/teleport.cpp
    src/game/guest_requests.cpp
    src/game/pvp.cpp
    src/game/human_camera.cpp
    src/game/server_world.cpp
    src/game/entity_states.cpp
    src/game/relay_probe.cpp
    src/game/retarget.cpp
    src/game/human_capsule.cpp
    src/game/human_look.cpp
    src/game/forms.cpp
    src/game/hud.cpp
    src/game/asset_override.cpp
    src/game/customization.cpp
    src/game/inventory_watch.cpp
    src/game/wallet.cpp
    src/game/map_teleport.cpp
    src/game/warpaint.cpp
    src/game/script_calls.cpp
    src/game/paint_pose.cpp
    src/game/state_probe.cpp
    src/game/emotes.cpp
    src/game/clothes_catalog.cpp
    src/game/notifications.cpp
    src/game/map_blips.cpp
)
add_library(AvatarMPGame SHARED ${AVATARMP_GAME_FILES})
target_include_directories(AvatarMPGame PRIVATE src
    $<TARGET_PROPERTY:Framework::Client,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_definitions(AvatarMPGame PRIVATE $<TARGET_PROPERTY:Framework::Client,INTERFACE_COMPILE_DEFINITIONS>)
target_compile_options(AvatarMPGame PRIVATE $<TARGET_PROPERTY:Framework::Client,INTERFACE_COMPILE_OPTIONS>)
# Its MinHook calls go to the core's (game/bridge/services_shim.cpp), under names of their own: the
# core links MinHook itself, and this DLL exports every symbol.
target_compile_definitions(AvatarMPGame PRIVATE MH_CreateHook=AvatarMPGame_MH_CreateHook MH_EnableHook=AvatarMPGame_MH_EnableHook
    MH_DisableHook=AvatarMPGame_MH_DisableHook MH_RemoveHook=AvatarMPGame_MH_RemoveHook)
set_target_properties(AvatarMPGame PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_link_options(AvatarMPGame PRIVATE /SAFESEH:NO /MANIFEST:NO)
target_link_libraries(AvatarMPGame PRIVATE windowscodecs ole32)

set(AVATARMP_CLIENT_FILES
    src/main.cpp
    src/core/game_module.cpp
    src/core/baseline_save.cpp
    src/core/application.cpp
    src/core/script_natives.cpp
    src/core/web_guard.cpp
    src/core/profile.cpp
    ../shared/register_entities.cpp
    src/core/dump.cpp
    src/core/trace.cpp
    src/core/crash.cpp
    src/core/checks.cpp
    src/core/call_trace.cpp
    src/core/watchdog.cpp
    src/core/hooks/direct_input.cpp
    src/core/hooks/swap_chain.cpp
    src/game/patterns.cpp
    src/sdk/patterns.cpp
    src/game/session_guard.cpp
    src/game/session_start.cpp
    ${AVATARMP_CLIENT_FEATURES}
    ${CMAKE_BINARY_DIR}/avatarmp_version.cpp
)

add_library(AvatarMPClient SHARED ${AVATARMP_CLIENT_FILES})
target_include_directories(AvatarMPClient PRIVATE src)

# Developer surfaces (docs/design/security_audit_2026-12-10.md M6): the live console's command-file pickup
# (console/in/*.cmd) and its raw memory verbs, and the game module's reload.flag. builds/build.bat passes
# -DAVATARMP_DEV from the AVATARMP_DEV environment variable (ON when unset) on every configure, so a
# published build (scripts/publish_beta.sh: AVATARMP_DEV=OFF) leaves nothing behind in the shared tree.
option(AVATARMP_DEV "Build the developer surfaces (console file pickup, raw memory verbs, reload.flag)" ON)
foreach(_avatarmp_target AvatarMPGame AvatarMPClient)
    target_compile_definitions(${_avatarmp_target} PRIVATE AVATARMP_DEV=$<BOOL:${AVATARMP_DEV}>)
endforeach()
target_link_libraries(AvatarMPClient Framework::Client d3d12 dxgi dxguid AvatarMPGame delayimp)
# The game module delay-loaded, and unloadable: core/game_module.h reloads it.
target_link_options(AvatarMPClient PRIVATE /SAFESEH:NO /MANIFEST:NO /DELAYLOAD:AvatarMPGame.dll /DELAY:UNLOAD)
# CEF, libnode and the helper executables next to the DLL
fw_stage_runtime(AvatarMPClient CLIENT)
# The in-game HTML pages (core/application.cpp UpdateWebUi): served as fw://ui/ from AvatarMP/ui.
add_custom_command(TARGET AvatarMPClient POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/ui $<TARGET_FILE_DIR:AvatarMPClient>/ui)
