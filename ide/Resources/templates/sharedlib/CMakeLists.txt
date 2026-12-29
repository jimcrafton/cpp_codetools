cmake_minimum_required(VERSION 3.21)
project({{name}} CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The program finds the DLL beside it: both are built into the same folder.
add_library({{name}} SHARED
    include/{{name}}/{{name}}.h
    src/{{name}}.cpp)
set_target_properties({{name}} PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_include_directories({{name}} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)

add_executable({{name}}_app
    app/main.cpp)
target_link_libraries({{name}}_app PRIVATE {{name}})
target_compile_options({{name}}_app PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)

# What Build > Build Installer ships: the C++ runtime too, for PCs that don't have it.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
include(InstallRequiredSystemLibraries)
install(TARGETS {{name}} {{name}}_app RUNTIME DESTINATION bin)
{{if tests}}
{{if tests}}add_subdirectory(tests)
