cmake_minimum_required(VERSION 3.25)
project(windows_paths LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(FETCHCONTENT_SOURCE_DIR_ZYDIS "${CMAKE_CURRENT_BINARY_DIR}")
set(FETCHCONTENT_SOURCE_DIR_TOMLPLUSPLUS "${CMAKE_CURRENT_BINARY_DIR}")
add_library(tomlplusplus::tomlplusplus INTERFACE IMPORTED)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/XbeTools.cmake)

add_executable(plain host.cpp)
add_executable(utf8 host.cpp)
xbe_utf8_paths(utf8)
