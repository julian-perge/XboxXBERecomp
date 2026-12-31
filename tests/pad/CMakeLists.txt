cmake_minimum_required(VERSION 3.24)
project(pad LANGUAGES C CXX)

find_package(SDL3 3.2 CONFIG QUIET)
if(NOT SDL3_FOUND)
    include(FetchContent)
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)
    # recomp mutations links the installed SDL, because a build of its own takes over a minute.
    set(SDL_INSTALL ON)
    set(SDL_TEST_LIBRARY OFF)
    # The test needs only the gamepads, and the rest is half of the compile.
    # On Linux, SDL without a window needs SDL_UNIX_CONSOLE_BUILD.
    set(SDL_UNIX_CONSOLE_BUILD ON)
    foreach(part AUDIO CAMERA DIALOG GPU OPENGL OPENGLES POWER RENDER SENSOR TRAY VIDEO VULKAN)
        set(SDL_${part} OFF)
    endforeach()
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.4.16 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(SDL3)
endif()

add_executable(host host.cpp ../../runtime/core/input.cpp)
target_compile_features(host PRIVATE cxx_std_20)
target_compile_options(host PRIVATE -Wall -Wextra)
target_include_directories(host PRIVATE ../../runtime)
target_link_libraries(host PRIVATE SDL3::SDL3)
