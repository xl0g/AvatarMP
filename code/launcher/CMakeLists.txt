# AvatarMPLauncher.exe: keeps a tester's copy of AvatarMP up to date from the update server (files on
# Cloudflare R2, see scripts/publish_beta.sh), then starts the game through Ubisoft Connect. Plain
# Win32, no Framework: it only downloads and copies files.
set(AVATARMP_UPDATE_URL "" CACHE STRING "Base URL of the published files (manifest.txt and files/)")
add_executable(AvatarMPLauncher WIN32 src/main.cpp)
target_compile_definitions(AvatarMPLauncher PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE AVATARMP_UPDATE_URL="${AVATARMP_UPDATE_URL}")
target_link_libraries(AvatarMPLauncher PRIVATE winhttp bcrypt shell32 advapi32 ole32 user32 gdi32)
set_target_properties(AvatarMPLauncher PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
