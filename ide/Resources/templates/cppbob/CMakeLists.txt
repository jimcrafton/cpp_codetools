cmake_minimum_required(VERSION 3.21)
project({{name}} CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# bobc: from BOB_ROOT (a bob checkout; CMakeUserPresets.json can set it, or the environment), else PATH.
set(BOB_ROOT "$ENV{BOB_ROOT}" CACHE PATH "A bob checkout with a built bobc")
set(bobc_folders)
if(BOB_ROOT)
    file(TO_CMAKE_PATH "${BOB_ROOT}" bob_root)
    set(bobc_folders "${bob_root}/out/build/x64-release/bin" "${bob_root}/out/build/x64-debug/bin")
endif()
find_program(BOBC_EXE bobc HINTS ${bobc_folders})
if(NOT BOBC_EXE)
    message(FATAL_ERROR "bobc.exe was not found: set BOB_ROOT to a bob checkout with a built bobc, or put bobc on PATH")
endif()

# bob/{{ident}}_lib.bob as a DLL; bobc writes its import library and C header beside it.
set(bob_out "${CMAKE_CURRENT_BINARY_DIR}/bob")
file(MAKE_DIRECTORY "${bob_out}")
add_custom_command(
    OUTPUT "${bob_out}/{{ident}}_lib.dll" "${bob_out}/{{ident}}_lib.lib" "${bob_out}/{{ident}}_lib.h"
    COMMAND "${BOBC_EXE}" --dll "${CMAKE_CURRENT_SOURCE_DIR}/bob/{{ident}}_lib.bob" -o "${bob_out}/{{ident}}_lib.dll" $<IF:$<CONFIG:Debug>,-O0,-O2>
    DEPENDS bob/{{ident}}_lib.bob "${BOBC_EXE}"
    COMMENT "Building {{ident}}_lib.dll with bobc"
    VERBATIM)
add_custom_target({{name}}_bob DEPENDS "${bob_out}/{{ident}}_lib.dll" SOURCES bob/{{ident}}_lib.bob)
add_library({{ident}}_lib SHARED IMPORTED)
set_target_properties({{ident}}_lib PROPERTIES
    IMPORTED_LOCATION "${bob_out}/{{ident}}_lib.dll"
    IMPORTED_IMPLIB "${bob_out}/{{ident}}_lib.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${bob_out}")

add_executable({{name}}
    src/main.cpp)
add_dependencies({{name}} {{name}}_bob)
target_link_libraries({{name}} PRIVATE {{ident}}_lib)
target_compile_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
# The DLL, beside the program.
add_custom_command(TARGET {{name}} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:{{name}}> $<TARGET_FILE_DIR:{{name}}>
    COMMAND_EXPAND_LISTS VERBATIM)

# What Build > Build Installer ships: the C++ runtime too, for PCs that don't have it.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
include(InstallRequiredSystemLibraries)
install(TARGETS {{name}} RUNTIME DESTINATION bin)
install(FILES $<TARGET_RUNTIME_DLLS:{{name}}> DESTINATION bin)
