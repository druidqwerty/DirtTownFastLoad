cmake_minimum_required(VERSION 3.20)
project(dirttown_fast_load VERSION 1.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Static MSVC runtime (/MT) so WinPixEventRuntime.dll has zero VC++ redistributable dependencies.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Enforce strictly KERNEL32.dll-only static imports at link time.
if(MSVC)
    set(CMAKE_C_STANDARD_LIBRARIES "kernel32.lib" CACHE STRING "" FORCE)
    set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib" CACHE STRING "" FORCE)
endif()

# Third-party: MinHook (static)
if(NOT TARGET minhook)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/minhook)
    if(TARGET minhook AND MSVC)
        target_compile_options(minhook PRIVATE /W0 /Brepro)
    endif()
endif()

# Native WinPixEventRuntime.dll drop-in (Dirt Town: Fast Load)
add_library(WinPixEventRuntime SHARED
    src/winpix.def
    src/winpix_exports.cpp
    src/dllmain.cpp
    src/logger.cpp
    src/config.cpp
    src/aob.cpp
    src/pack_mmap.cpp
    src/lru_cache.cpp
    src/stamp_cache.cpp
    src/pic_cache.cpp
    src/hooks.cpp
)
set_target_properties(WinPixEventRuntime PROPERTIES
    PREFIX ""
    OUTPUT_NAME "WinPixEventRuntime"
    SUFFIX ".dll"
)
target_include_directories(WinPixEventRuntime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(WinPixEventRuntime PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)
if(MSVC)
    target_compile_options(WinPixEventRuntime PRIVATE /W4 /WX /utf-8 /Brepro)
    target_link_options(WinPixEventRuntime PRIVATE /Brepro)
endif()
target_link_libraries(WinPixEventRuntime PRIVATE minhook)

target_compile_definitions(WinPixEventRuntime PRIVATE DTFL_VERSION="${PROJECT_VERSION}")

# Separate executables keep the failing allocator and test doubles out of the DLL.
enable_testing()
function(dtfl_test name)
    add_executable(${name} tests/${name}.cpp ${ARGN})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(${name} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE DTFL_VERSION="${PROJECT_VERSION}")
    if(MSVC)
        target_compile_options(${name} PRIVATE /W4 /WX /utf-8 /Brepro)
        target_link_options(${name} PRIVATE /Brepro)
    endif()
    if(name STREQUAL "test_fast_load")
        add_dependencies(${name} WinPixEventRuntime)
        add_test(NAME ${name} COMMAND ${name} $<TARGET_FILE:WinPixEventRuntime>)
    else()
        add_test(NAME ${name} COMMAND ${name})
    endif()
    set_tests_properties(${name} PROPERTIES TIMEOUT 90)
endfunction()

dtfl_test(test_fast_load src/logger.cpp src/config.cpp src/aob.cpp src/pack_mmap.cpp
          src/lru_cache.cpp src/stamp_cache.cpp src/pic_cache.cpp)
dtfl_test(test_lru_snapshots src/lru_cache.cpp)
dtfl_test(test_stamp_full src/stamp_cache.cpp src/pic_cache.cpp)
dtfl_test(test_picture_pipeline src/logger.cpp src/config.cpp src/aob.cpp src/pack_mmap.cpp
          src/lru_cache.cpp src/stamp_cache.cpp src/pic_cache.cpp)
target_link_libraries(test_picture_pipeline PRIVATE minhook)
