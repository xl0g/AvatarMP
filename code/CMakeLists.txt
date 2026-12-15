include(UpdateGitHash)

update_git_version(AVATARMP "${CMAKE_CURRENT_SOURCE_DIR}/shared/version.cpp.in" "${CMAKE_BINARY_DIR}/avatarmp_version.cpp")

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# The game is Windows x64 only; the server builds everywhere.
if(CMAKE_CL_64)
    add_subdirectory(client)
    add_subdirectory(proxy)
    add_subdirectory(launcher)
endif()

add_subdirectory(server)
add_subdirectory(tests)
