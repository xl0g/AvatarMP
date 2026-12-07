# Features are globbed (project_architecture.md 2.1): adding one needs no edit here.
file(GLOB_RECURSE AVATARMP_SERVER_FEATURES CONFIGURE_DEPENDS "src/features/*/*.cpp")

set(AVATARMP_SERVER_FILES
    src/main.cpp
    src/core/server.cpp
    src/core/script_world.cpp
    ../shared/register_entities.cpp
    ${CMAKE_BINARY_DIR}/avatarmp_version.cpp
    ${AVATARMP_SERVER_FEATURES}
)

add_executable(AvatarMPServer ${AVATARMP_SERVER_FILES})
target_include_directories(AvatarMPServer PRIVATE src)
target_link_libraries(AvatarMPServer Framework::Server)
# libnode and the crash handler next to the binary, $ORIGIN on Linux
fw_stage_runtime(AvatarMPServer SERVER)

if(WIN32)
    target_compile_definitions(AvatarMPServer PRIVATE NOMINMAX _USE_MATH_DEFINES)
endif()
