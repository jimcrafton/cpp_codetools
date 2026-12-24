cmake_minimum_required(VERSION 3.21)
project({{name}} CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library({{name}} STATIC
    include/{{name}}/{{name}}.h
    src/{{name}}.cpp)
target_include_directories({{name}} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options({{name}} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
{{if tests}}
{{if tests}}add_subdirectory(tests)
