# Benchmarks (docs/benchmarks.md). Not run by the tests; build Release and run them directly, or through
# tools/bench/run_bench.ps1.

# cpptools_bench: lexing/highlighting, libclang (parse, reparse, completion) and the project index, no window.
add_executable(cpptools_bench
    bench_main.cpp
    bench_lex.cpp
    bench_clang.cpp
    bench_index.cpp
    bench_util.cpp
    bench_util.h
    bench_phases.h)
target_link_libraries(cpptools_bench PRIVATE cpptools lex)
if(WIN32)
    target_link_libraries(cpptools_bench PRIVATE psapi)   # GetProcessMemoryInfo
endif()
if(MSVC)
    target_compile_options(cpptools_bench PRIVATE /utf-8)
endif()
cpptools_copy_libclang_dll(cpptools_bench)

# codetools_bench_gui: the editor's responsiveness in the real IDE, driven like the GUI tests (guitest_driver).
if(TARGET guitest_driver)
    add_executable(codetools_bench_gui gui_bench.cpp bench_util.cpp bench_util.h)
    target_link_libraries(codetools_bench_gui PRIVATE guitest_driver psapi winmm)
    add_dependencies(codetools_bench_gui codetools)
    target_compile_definitions(codetools_bench_gui PRIVATE CODETOOLS_EXE="$<TARGET_FILE:codetools>")
    if(MSVC)
        target_compile_options(codetools_bench_gui PRIVATE /utf-8)
    endif()
endif()
