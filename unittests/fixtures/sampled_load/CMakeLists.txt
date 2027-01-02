# A program of known shares, added once with SAMPLED_FLAGS of an optimized build and once of one that isn't: sampled_load${SAMPLED_NAME}.exe
# and sampled_part${SAMPLED_NAME}.dll. In folders of their own because the flags to replace are the folder's.
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "${SAMPLED_FLAGS} /Zi")
    set(CMAKE_CXX_FLAGS_RELEASE "${SAMPLED_FLAGS} /Zi")
endif()
add_library(sampled_part${SAMPLED_NAME} SHARED sampled_part.cpp sampled_spin.h)
add_executable(sampled_load${SAMPLED_NAME} sampled_load.cpp sampled_spin.h)
target_link_libraries(sampled_load${SAMPLED_NAME} PRIVATE sampled_part${SAMPLED_NAME})
if(MSVC)
    target_link_options(sampled_part${SAMPLED_NAME} PRIVATE /DEBUG /INCREMENTAL:NO)
    target_link_options(sampled_load${SAMPLED_NAME} PRIVATE /DEBUG /INCREMENTAL:NO)
endif()
