# Features are globbed (project_architecture.md 2.1): adding one needs no edit here.
file(GLOB_RECURSE AVATARMP_SERVER_FEATURES CONFIGURE_DEPENDS "src/features/*/*.cpp")

set(AVATARMP_SERVER_FILES
    src/main.cpp
    src/core/server.cpp
    ../shared/register_entities.cpp
    ${CMAKE_BINARY_DIR}/avatarmp_version.cpp
    ${AVATARMP_SERVER_FEATURES}
)

# The player database (features/persistence): SQLite's amalgamation, scripts/fetch_sqlite.sh.
set(AVATARMP_SQLITE_DIR "${CMAKE_SOURCE_DIR}/_external/sqlite")
if(NOT EXISTS "${AVATARMP_SQLITE_DIR}/sqlite3.c")
    message(FATAL_ERROR "SQLite not found in ${AVATARMP_SQLITE_DIR}: run scripts/fetch_sqlite.sh")
endif()
enable_language(C)
add_library(AvatarMPSqlite STATIC "${AVATARMP_SQLITE_DIR}/sqlite3.c")
target_include_directories(AvatarMPSqlite PUBLIC "${AVATARMP_SQLITE_DIR}")
target_compile_definitions(AvatarMPSqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0)
set_target_properties(AvatarMPSqlite PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(UNIX)
    target_link_libraries(AvatarMPSqlite PUBLIC pthread m)
endif()

add_executable(AvatarMPServer ${AVATARMP_SERVER_FILES})
target_include_directories(AvatarMPServer PRIVATE src)
target_link_libraries(AvatarMPServer Framework::Server AvatarMPSqlite)
# libnode and the crash handler next to the binary, $ORIGIN on Linux
fw_stage_runtime(AvatarMPServer SERVER)

if(WIN32)
    target_compile_definitions(AvatarMPServer PRIVATE NOMINMAX _USE_MATH_DEFINES)
endif()
