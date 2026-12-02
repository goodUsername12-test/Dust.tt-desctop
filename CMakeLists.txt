cmake_minimum_required(VERSION 3.20)
project(dustcode VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(DUSTCODE_CORE_SOURCES
    src/json.cpp
    src/sse_parser.cpp
    src/diff.cpp
    src/http_client.cpp
    src/config.cpp
    src/dust_api.cpp
    src/local_tools.cpp
    src/mcp_bridge.cpp
    src/tool_loop.cpp
    src/cli.cpp
)

add_library(dustcode_core STATIC ${DUSTCODE_CORE_SOURCES})
target_include_directories(dustcode_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(MSVC)
    target_compile_options(dustcode_core PRIVATE
        /W4 /WX /utf-8 /EHsc /sdl /guard:cf
    )
    target_compile_definitions(dustcode_core PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    )
    target_link_libraries(dustcode_core PUBLIC winhttp crypt32 advapi32)
else()
    target_compile_options(dustcode_core PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
    find_package(Threads REQUIRED)
    target_link_libraries(dustcode_core PUBLIC Threads::Threads)
    if(WIN32)
        target_link_libraries(dustcode_core PUBLIC winhttp crypt32 advapi32)
    endif()
endif()

set(DUSTCODE_EXE_SOURCES src/main.cpp)
if(MSVC)
    list(APPEND DUSTCODE_EXE_SOURCES resources/dustcode.rc resources/dustcode.manifest)
endif()

add_executable(dustcode ${DUSTCODE_EXE_SOURCES})
target_link_libraries(dustcode PRIVATE dustcode_core)
if(MSVC)
    target_link_options(dustcode PRIVATE /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)
endif()

enable_testing()
add_executable(dustcode_tests tests/test_main.cpp)
target_link_libraries(dustcode_tests PRIVATE dustcode_core)
if(MSVC)
    target_compile_options(dustcode_tests PRIVATE /W4 /WX /utf-8 /EHsc /sdl)
    target_compile_definitions(dustcode_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    )
    target_link_libraries(dustcode_tests PRIVATE ws2_32)
else()
    target_compile_options(dustcode_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME dustcode_unit_and_integration COMMAND dustcode_tests)
