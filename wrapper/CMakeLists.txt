cmake_minimum_required(VERSION 3.24)
project(forcecommander_port C)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "The game is 32-bit: configure with -A Win32")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The port's DLL: Resource\dinput.dll next to Focom.exe.
add_library(port SHARED src/main.c src/registry.c src/files.c src/game.c src/ddraw7.c src/dd7_ddraw.c src/dd7_device.c src/gpu9.c src/ddlog.c src/diag.c src/input.c src/log.c src/port.def)
set_target_properties(port PROPERTIES OUTPUT_NAME dinput RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/port ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/port)
target_compile_definitions(port PRIVATE WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(port PRIVATE /W3 /utf-8)
target_link_libraries(port PRIVATE d3d9 dxguid winmm user32)

# The language launcher: ForceCommander.exe next to Resource\.
add_executable(launcher WIN32 ../launcher/launcher.c ../launcher/launcher.manifest)
set_target_properties(launcher PROPERTIES OUTPUT_NAME ForceCommander RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/launcher)
target_compile_definitions(launcher PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(launcher PRIVATE /W3 /utf-8)
target_link_libraries(launcher PRIVATE comctl32 shell32)
