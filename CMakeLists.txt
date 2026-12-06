cmake_minimum_required(VERSION 3.24...3.31)
cmake_policy(SET CMP0091 NEW)

# The Framework: the pinned prebuilt SDK (cmake/FrameworkPin.cmake), a local install tree
# (-DFW_SDK_ROOT) or a source checkout built alongside (-DFW_SOURCE_DIR). Must precede project():
# it selects the vcpkg toolchain.
# The Windows build container has no git: a Framework built from source finds v8pp checked out
# beforehand (at the commit vendors/v8pp pins) instead of cloning it.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/_external/v8pp/v8pp")
    set(FETCHCONTENT_SOURCE_DIR_V8PP "${CMAKE_CURRENT_SOURCE_DIR}/_external/v8pp" CACHE PATH "" FORCE)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FrameworkBootstrap.cmake)

project(AvatarMP CXX)
fw_bootstrap_finish()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/")

add_subdirectory(code)

# Developer tool: the game's shaders disassembled (tools/shader_disasm, docs/re/mmb_format.md).
if(WIN32)
    add_executable(ShaderDisasm tools/shader_disasm/main.cpp)
endif()

# Deployment key for every RPC identifier, handed to the Framework at runtime through
# InstanceOptions::rpcIdentifierSalt. Client and server must carry the same value.
set(FW_RPC_IDENTIFIER_SALT "" CACHE STRING "64-bit salt keying every RPC identifier; must match on client and server")
if(NOT FW_RPC_IDENTIFIER_SALT STREQUAL "")
    string(REGEX REPLACE "[uUlL]+$" "" _avatarmp_rpc_salt "${FW_RPC_IDENTIFIER_SALT}")
    if(NOT _avatarmp_rpc_salt MATCHES "^(0[xX][0-9a-fA-F]+|[0-9]+)$")
        message(FATAL_ERROR "FW_RPC_IDENTIFIER_SALT must be a hexadecimal (0x...) or decimal integer")
    endif()
    foreach(_avatarmp_target AvatarMPClient AvatarMPServer)
        if(TARGET ${_avatarmp_target})
            target_compile_definitions(${_avatarmp_target} PRIVATE AVATARMP_RPC_IDENTIFIER_SALT=${_avatarmp_rpc_salt}ULL)
        endif()
    endforeach()
endif()
