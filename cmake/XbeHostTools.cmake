# A cross build runs xbe_recomp on the xbe, so it needs one for the machine that builds. cmake/host-tools is built as a
# project of its own with the host's clang and no toolchain file, from the Zydis and toml++ sources this build already
# fetched. Sets XBE_HOST_RECOMP, the program, and the target xbe_host_tools that builds it.
include_guard(GLOBAL)

include(ExternalProject)
find_program(XBE_HOST_C_COMPILER clang HINTS ${XBE_LLVM_BIN} REQUIRED)
find_program(XBE_HOST_CXX_COMPILER clang++ HINTS ${XBE_LLVM_BIN} REQUIRED)
set(XBE_HOST_RECOMP ${CMAKE_BINARY_DIR}/host-tools/xbe_recomp)
ExternalProject_Add(xbe_host_tools
    SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/host-tools
    BINARY_DIR ${CMAKE_BINARY_DIR}/host-tools
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=${XBE_HOST_C_COMPILER}
               -DCMAKE_CXX_COMPILER=${XBE_HOST_CXX_COMPILER} -DFETCHCONTENT_SOURCE_DIR_ZYDIS=${zydis_SOURCE_DIR}
               -DFETCHCONTENT_SOURCE_DIR_TOMLPLUSPLUS=${tomlplusplus_SOURCE_DIR}
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target xbe_recomp
    # each build asks the inner one, which alone knows whether a source of xbe_recomp changed
    BUILD_ALWAYS TRUE
    BUILD_BYPRODUCTS ${XBE_HOST_RECOMP}
    INSTALL_COMMAND "")
