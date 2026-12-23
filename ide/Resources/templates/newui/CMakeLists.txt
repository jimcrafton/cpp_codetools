cmake_minimum_required(VERSION 3.28)
project({{name}} CXX)

set(CMAKE_CXX_STANDARD 17)   # newui's headers don't compile as C++20 with MSVC
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# newui, downloaded when this is first configured. FETCHCONTENT_SOURCE_DIR_NEWUI (CMakeUserPresets.json can set it) uses a
# checkout of your own instead.
include(FetchContent)
FetchContent_Declare(newui
    GIT_REPOSITORY https://github.com/jimcrafton/newui.git
    GIT_TAG 20eebf985148ce88583402b87d53f0bb3e99c464
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(newui)

add_executable({{name}} WIN32
    src/main.cpp)
target_link_libraries({{name}} PRIVATE newui)
target_compile_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
target_link_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:mainCRTStartup>)   # main() in a program with no console
newui_add_resources({{name}} "${CMAKE_CURRENT_SOURCE_DIR}/Resources")
