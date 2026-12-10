# AvatarMPLauncher.exe: a server browser that keeps a tester's copy of AvatarMP up to date from the
# update server (files on Cloudflare R2, see scripts/publish_beta.sh), updates itself, and starts the
# game through Ubisoft Connect joined to the chosen server. Win32 + WebView2 (ui/index.html), no
# Framework. The WebView2 SDK comes from scripts/fetch_webview2.sh (into _external/webview2).
set(AVATARMP_UPDATE_URL "" CACHE STRING "Base URL of the published files (manifest.txt and files/)")
# scripts/publish_beta.sh writes the URL it publishes for here (the build container does not pass
# cache arguments through); it wins over the cache variable.
set(AVATARMP_UPDATE_URL_FILE "${CMAKE_CURRENT_SOURCE_DIR}/update_url.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AVATARMP_UPDATE_URL_FILE}")
if(EXISTS "${AVATARMP_UPDATE_URL_FILE}")
    file(READ "${AVATARMP_UPDATE_URL_FILE}" AVATARMP_UPDATE_URL)
    string(STRIP "${AVATARMP_UPDATE_URL}" AVATARMP_UPDATE_URL)
endif()
message(STATUS "AvatarMPLauncher update URL: '${AVATARMP_UPDATE_URL}'")
# Where session traces go (the launcher's only report destination; empty: the update host's game API
# on port 27015 when the update URL is http, else no reports). Written by scripts/publish_beta.sh
# from AVATARMP_REPORT_URL.
set(AVATARMP_REPORT_URL "" CACHE STRING "URL the launcher posts session traces to (POST .../avatarmp/report)")
set(AVATARMP_REPORT_URL_FILE "${CMAKE_CURRENT_SOURCE_DIR}/report_url.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AVATARMP_REPORT_URL_FILE}")
if(EXISTS "${AVATARMP_REPORT_URL_FILE}")
    file(READ "${AVATARMP_REPORT_URL_FILE}" AVATARMP_REPORT_URL)
    string(STRIP "${AVATARMP_REPORT_URL}" AVATARMP_REPORT_URL)
endif()
message(STATUS "AvatarMPLauncher report URL: '${AVATARMP_REPORT_URL}'")
set(AVATARMP_WEBVIEW2_DIR "${CMAKE_SOURCE_DIR}/_external/webview2" CACHE PATH "WebView2 SDK (WebView2.h, WebView2LoaderStatic.lib)")
if(NOT EXISTS "${AVATARMP_WEBVIEW2_DIR}/WebView2.h")
    message(FATAL_ERROR "WebView2 SDK not found in ${AVATARMP_WEBVIEW2_DIR}: run scripts/fetch_webview2.sh")
endif()
add_executable(AvatarMPLauncher WIN32 src/main.cpp src/update_key.h src/launcher.rc)
set_source_files_properties(src/launcher.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui/index.html")
target_include_directories(AvatarMPLauncher PRIVATE "${AVATARMP_WEBVIEW2_DIR}" "${CMAKE_SOURCE_DIR}/code")
target_compile_definitions(AvatarMPLauncher PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE AVATARMP_UPDATE_URL="${AVATARMP_UPDATE_URL}" AVATARMP_REPORT_URL="${AVATARMP_REPORT_URL}")
target_link_libraries(AvatarMPLauncher PRIVATE "${AVATARMP_WEBVIEW2_DIR}/WebView2LoaderStatic.lib" winhttp bcrypt shell32 advapi32 ole32 user32 gdi32 dwmapi version shlwapi)
set_target_properties(AvatarMPLauncher PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
# The game folder (Program Files) needs administrator rights to update and to run the mod.
target_link_options(AvatarMPLauncher PRIVATE "/MANIFESTUAC:level='requireAdministrator'")
