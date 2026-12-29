cmake_minimum_required(VERSION 3.20)
project(settings_test LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(tomlplusplus)

add_executable(host host.cpp ../../runtime/app/settings.cpp ../../runtime/app/setting_list.cpp)
target_compile_features(host PRIVATE cxx_std_20)
target_include_directories(host PRIVATE ../../runtime)
target_link_libraries(host PRIVATE tomlplusplus::tomlplusplus)
