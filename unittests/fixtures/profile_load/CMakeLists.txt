# Optimized in every configuration, with symbols: a Debug build inlines nothing. In a folder of its own because the flags to replace
# (/Od /Ob0 /RTC1) are the folder's.
if(MSVC)
    set(CMAKE_CXX_FLAGS_DEBUG "/O2 /Ob2 /Zi")
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Ob2 /Zi")
endif()
add_executable(profile_load profile_load.cpp)
if(MSVC)
    target_link_options(profile_load PRIVATE /DEBUG /INCREMENTAL:NO)
endif()
