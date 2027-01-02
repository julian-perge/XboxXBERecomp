cmake_minimum_required(VERSION 3.25)
project(sound_output LANGUAGES CXX)

add_executable(host host.cpp ../../runtime/audio/xaudio2.cpp)
target_compile_features(host PRIVATE cxx_std_20)
target_include_directories(host PRIVATE ../../runtime)
target_link_libraries(host PRIVATE xaudio2 ole32)
install(TARGETS host RUNTIME DESTINATION .)
