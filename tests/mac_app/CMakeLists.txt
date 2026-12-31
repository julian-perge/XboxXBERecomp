cmake_minimum_required(VERSION 3.20)
project(mac_app_test LANGUAGES CXX)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0 GIT_SHALLOW TRUE)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.9b GIT_SHALLOW TRUE)
# Only the headers: a folder without a CMakeLists.txt keeps SDL out of the build.
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.4.16 GIT_SHALLOW TRUE
    SOURCE_SUBDIR include)
FetchContent_MakeAvailable(tomlplusplus imgui SDL3)

set(RUNTIME ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime)
file(CONFIGURE OUTPUT image_symbols.h CONTENT "#define IMAGE_XBE \"default.xbe\"\n")
set(LOADER ${CMAKE_BINARY_DIR}/libvulkan.dylib)
file(TOUCH ${LOADER})

add_executable(Game host.cpp ${RUNTIME}/app/main_sdl.cpp ${RUNTIME}/app/prepare.cpp ${RUNTIME}/app/game_code_sdl.cpp
    ${RUNTIME}/app/game_files.cpp ${RUNTIME}/app/message.cpp ${RUNTIME}/app/settings.cpp ${RUNTIME}/app/setting_list.cpp
    ${RUNTIME}/app/title_image.cpp
    ${RUNTIME}/core/host.cpp ${RUNTIME}/core/log.cpp ${RUNTIME}/kernel/crypto.cpp ${RUNTIME}/kernel/disc.cpp)
target_compile_features(Game PRIVATE cxx_std_20)
target_compile_definitions(Game PRIVATE XBE_VULKAN_LIBRARY="${LOADER}" GAME_SHA1="92b9dce5d1340eb2a6dcf81eaf2042b0ee47940e")
target_include_directories(Game PRIVATE ${RUNTIME} ${CMAKE_BINARY_DIR})
target_include_directories(Game SYSTEM PRIVATE ${imgui_SOURCE_DIR} ${sdl3_SOURCE_DIR}/include)
target_link_libraries(Game PRIVATE tomlplusplus::tomlplusplus)
# The start ends when the game window is open, so what only the events and the game call stays undefined. The old form
# of binding looks a function up at its first call, not when the program starts.
target_link_options(Game PRIVATE -Wl,-dead_strip,-undefined,dynamic_lookup,-no_fixup_chains)
