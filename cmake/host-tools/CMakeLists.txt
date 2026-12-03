# xbe_recomp and xbe_symbols alone, for the machine that builds. A cross build of the Windows target configures this
# folder as a project of its own (cmake/XbeWindowsCross.cmake), because its own xbe_recomp is a Windows program.
cmake_minimum_required(VERSION 3.25)
project(xbe_host_tools LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../XbeTools.cmake)
