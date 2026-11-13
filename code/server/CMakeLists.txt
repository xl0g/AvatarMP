set(AVATARMP_SERVER_FILES
    src/main.cpp
    src/core/server.cpp
    ../shared/entities/register_entities.cpp
    ${CMAKE_BINARY_DIR}/avatarmp_version.cpp
)

add_executable(AvatarMPServer ${AVATARMP_SERVER_FILES})
target_include_directories(AvatarMPServer PRIVATE src)
target_link_libraries(AvatarMPServer Framework::Server)
# libnode and the crash handler next to the binary, $ORIGIN on Linux
fw_stage_runtime(AvatarMPServer SERVER)

if(WIN32)
    target_compile_definitions(AvatarMPServer PRIVATE NOMINMAX _USE_MATH_DEFINES)
endif()
