cmake_minimum_required(VERSION 3.21)
project({{name}} CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable({{name}}
    src/main.cpp)
target_compile_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)

# What Build > Build Installer ships: the C++ runtime too, for PCs that don't have it.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
include(InstallRequiredSystemLibraries)
install(TARGETS {{name}} RUNTIME DESTINATION bin)
{{if tests}}
{{if tests}}add_subdirectory(tests)
