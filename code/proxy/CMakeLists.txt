# dinput8.dll placed next to afop.exe: the game loads it on its own, and it loads the client.
add_library(AvatarMPProxy SHARED src/dllmain.cpp src/dinput8.def)
set_target_properties(AvatarMPProxy PROPERTIES OUTPUT_NAME dinput8)
target_compile_definitions(AvatarMPProxy PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
# The C++ runtime linked in: the proxy loads before the game has picked its MSVCP140, and Proton's
# own MSVCP140 is Wine's reimplementation.
set_target_properties(AvatarMPProxy PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
