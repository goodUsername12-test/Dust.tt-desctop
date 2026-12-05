cmake_minimum_required(VERSION 3.20)
project(dustcode VERSION 3.1.0 LANGUAGES CXX)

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
    src/oauth.cpp
    src/dust_api.cpp
    src/os_sandbox.cpp
    src/coding_engine.cpp
    src/github_cloud_compile.cpp
    src/local_tools.cpp
    src/mcp_bridge.cpp
    src/tool_loop.cpp
    src/cli.cpp
)

add_library(dustcode_core STATIC ${DUSTCODE_CORE_SOURCES})
target_include_directories(dustcode_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
set_target_properties(dustcode_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(MSVC)
    target_compile_options(dustcode_core PRIVATE
        /W4 /WX /utf-8 /EHsc /sdl /guard:cf
    )
    target_compile_definitions(dustcode_core PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    )
    target_link_libraries(dustcode_core PUBLIC winhttp crypt32 advapi32 userenv user32)
else()
    target_compile_options(dustcode_core PRIVATE
        -Wall -Wextra -Wpedantic -Werror -Wshadow
    )
    find_package(Threads REQUIRED)
    target_link_libraries(dustcode_core PUBLIC Threads::Threads)
    if(WIN32)
        target_link_libraries(dustcode_core PUBLIC winhttp crypt32 advapi32 userenv user32)
    endif()
endif()

# Native C++20 C-ABI shared library consumed by the C# WPF Desktop UI
add_library(dustcode_native SHARED src/native_bridge.cpp)
target_link_libraries(dustcode_native PRIVATE dustcode_core)
if(MSVC)
    target_compile_options(dustcode_native PRIVATE /W4 /WX /utf-8 /EHsc /sdl /guard:cf)
    target_compile_definitions(dustcode_native PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS DUSTCODE_NATIVE_EXPORTS
    )
    target_link_options(dustcode_native PRIVATE /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)
else()
    target_compile_options(dustcode_native PRIVATE -Wall -Wextra -Wpedantic -Werror -Wshadow)
endif()

if(MSVC)
    # Name the C++ CLI binary dustcode_cli.exe on Windows so build/Release/dustcode.exe
    # is unambiguously the standalone C# WPF + C++20 Desktop Application.
    add_executable(dustcode_cli src/main.cpp resources/dustcode.rc resources/dustcode.manifest)
    target_link_libraries(dustcode_cli PRIVATE dustcode_core)
    target_link_options(dustcode_cli PRIVATE /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)

    find_program(PWSH_EXE NAMES pwsh powershell REQUIRED)
    add_custom_target(dustcode_desktop ALL
        COMMAND ${PWSH_EXE} -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/build_desktop.ps1"
            -SourceDir "${CMAKE_CURRENT_SOURCE_DIR}"
            -BinaryDir "${CMAKE_BINARY_DIR}"
            -NativeDll "$<TARGET_FILE:dustcode_native>"
            -Config "$<CONFIG>"
        DEPENDS dustcode_native
        COMMENT "Publishing standalone single-file DustCode Desktop (C# WPF + embedded C++20 core + icon)"
        VERBATIM
    )
else()
    add_executable(dustcode src/main.cpp)
    target_link_libraries(dustcode PRIVATE dustcode_core)
endif()

enable_testing()
add_executable(dustcode_tests tests/test_main.cpp src/native_bridge.cpp)
target_link_libraries(dustcode_tests PRIVATE dustcode_core)
if(MSVC)
    target_compile_options(dustcode_tests PRIVATE /W4 /WX /utf-8 /EHsc /sdl)
    target_compile_definitions(dustcode_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    )
    target_link_libraries(dustcode_tests PRIVATE ws2_32)
else()
    target_compile_options(dustcode_tests PRIVATE -Wall -Wextra -Wpedantic -Werror -Wshadow)
endif()
add_test(NAME dustcode_unit_and_integration COMMAND dustcode_tests)

if(MSVC)
    add_test(NAME dustcode_desktop_standalone_selftest
        COMMAND ${PWSH_EXE} -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_desktop_selftest.ps1"
            -BinaryDir "${CMAKE_BINARY_DIR}"
            -SourceDir "${CMAKE_CURRENT_SOURCE_DIR}"
    )
endif()
