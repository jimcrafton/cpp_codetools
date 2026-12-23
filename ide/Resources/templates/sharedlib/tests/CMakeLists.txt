# GoogleTest 1.17.0, downloaded when this is first configured.
include(FetchContent)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG 52eb8108c5bdec04579160ae17225d66034bd723)
FetchContent_MakeAvailable(googletest)

add_executable({{name}}_tests
    {{name}}_tests.cpp)
target_link_libraries({{name}}_tests PRIVATE {{name}} GTest::gtest_main)
# The DLL, beside the tests.
add_custom_command(TARGET {{name}}_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:{{name}}_tests> $<TARGET_FILE_DIR:{{name}}_tests>
    COMMAND_EXPAND_LISTS VERBATIM)
