cmake_minimum_required(VERSION 3.25)
project(game LANGUAGES C CXX)

include(FetchContent)
FetchContent_Declare(library URL ${CMAKE_CURRENT_SOURCE_DIR}/library)
FetchContent_MakeAvailable(library)

if(DEFINED ENV{CUT_OFF_THE_CONFIGURE_STEP})
    message(FATAL_ERROR "cut off, as the test asks")
endif()

add_custom_command(OUTPUT made.cpp
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/source_of_made.txt made.cpp)
add_library(own STATIC own.c own.cpp ${CMAKE_CURRENT_BINARY_DIR}/made.cpp)
set_target_properties(own PROPERTIES POSITION_INDEPENDENT_CODE ON)
include(sdk/cmake/XbeGameCode.cmake)
add_executable(Game main.cpp last.cpp)
xbe_add_game_code(Game $<TARGET_OBJECTS:own>)
set_target_properties(Game_code PROPERTIES LINKER_LANGUAGE CXX)
set_source_files_properties(last.cpp PROPERTIES OBJECT_DEPENDS
    ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}own${CMAKE_STATIC_LIBRARY_SUFFIX})
target_link_libraries(Game PRIVATE own library)
