# The one AvatarMP test executable (docs/design/regression_testing.md "Unit tests"): every pure
# policy of the server, the shared code and the platform-independent client headers, one module
# each (*_ut.h), on the Framework's unit harness. A new policy gets a module here, never a new target.

# The harness (unit.h): include/framework-tests in the SDK, code/tests in a Framework checkout.
find_path(AVATARMP_UNIT_DIR unit.h
    PATHS "${Framework_SDK_ROOT}/include/framework-tests" "${FW_SOURCE_DIR}/code/tests"
    NO_DEFAULT_PATH)
if(NOT AVATARMP_UNIT_DIR)
    message(STATUS "AvatarMPTests: no unit.h in this Framework, the tests are not built")
    return()
endif()

add_executable(AvatarMPTests
    main.cpp
    ../server/src/features/security/health_authority.cpp
)
target_include_directories(AvatarMPTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ../server/src ${AVATARMP_UNIT_DIR})
target_link_libraries(AvatarMPTests Framework::Server)
fw_stage_runtime(AvatarMPTests SERVER)

if(WIN32)
    target_compile_definitions(AvatarMPTests PRIVATE NOMINMAX _USE_MATH_DEFINES)
endif()
