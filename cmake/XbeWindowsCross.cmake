# The Windows target built on a Linux host. XbeRecomp.cmake takes four things from the Windows toolchain of a
# Windows host that this host does not have: an xbe_recomp it can run, lld-link.exe to make code.lib, clang.exe and
# lld-link.exe for the compiler folder, and the Visual C++ runtime DLLs that release.bat copies out of Visual Studio.
# This file gets each one another way. The game repository's toolchain file sets the compiler and the Windows sysroot.
include_guard(GLOBAL)

# clang.exe and lld-link.exe of the compiler folder come from LLVM's Windows release. Both are whole programs that
# import only DLLs of Windows itself. XBE_LLVM_WINDOWS_DIR names a folder that already holds the two, and then nothing
# is downloaded.
set(XBE_LLVM_WINDOWS_VERSION 23.1.7)
set(XBE_LLVM_WINDOWS_SHA256 525654af41500b4ead89a02f1657d23fc1351ffb3950a936155fd19bf77c5322)
if(NOT XBE_LLVM_WINDOWS_DIR)
    set(XBE_LLVM_WINDOWS_DIR ${CMAKE_BINARY_DIR}/_deps/llvm-windows-${XBE_LLVM_WINDOWS_VERSION})
    if(NOT EXISTS ${XBE_LLVM_WINDOWS_DIR}/clang.exe OR NOT EXISTS ${XBE_LLVM_WINDOWS_DIR}/lld-link.exe)
        # CMake cannot unpack this archive itself: it is compressed with a 1 GB zstd window, which CMake refuses
        find_program(XBE_ZSTD zstd REQUIRED)
        find_program(XBE_TAR tar REQUIRED)
        set(llvm_name clang+llvm-${XBE_LLVM_WINDOWS_VERSION}-x86_64-pc-windows-msvc)
        set(llvm_archive ${CMAKE_BINARY_DIR}/_deps/${llvm_name}.tar.zst)
        message(STATUS "Downloading ${llvm_name}.tar.zst (275 MB) for the compiler folder")
        file(DOWNLOAD
            https://github.com/llvm/llvm-project/releases/download/llvmorg-${XBE_LLVM_WINDOWS_VERSION}/${llvm_name}.tar.zst
            ${llvm_archive} EXPECTED_HASH SHA256=${XBE_LLVM_WINDOWS_SHA256})
        # into a folder beside the final one, so a stopped unpack leaves no half-written clang.exe behind
        file(REMOVE_RECURSE ${XBE_LLVM_WINDOWS_DIR}.tmp)
        file(MAKE_DIRECTORY ${XBE_LLVM_WINDOWS_DIR}.tmp)
        execute_process(
            COMMAND ${XBE_ZSTD} -d --long=30 -c ${llvm_archive}
            COMMAND ${XBE_TAR} -x -f - -C ${XBE_LLVM_WINDOWS_DIR}.tmp --strip-components=2
                    ${llvm_name}/bin/clang.exe ${llvm_name}/bin/lld-link.exe
            COMMAND_ERROR_IS_FATAL ANY)
        file(REMOVE_RECURSE ${XBE_LLVM_WINDOWS_DIR})
        file(RENAME ${XBE_LLVM_WINDOWS_DIR}.tmp ${XBE_LLVM_WINDOWS_DIR})
        file(REMOVE ${llvm_archive})
    endif()
elseif(NOT EXISTS ${XBE_LLVM_WINDOWS_DIR}/clang.exe OR NOT EXISTS ${XBE_LLVM_WINDOWS_DIR}/lld-link.exe)
    message(FATAL_ERROR "XBE_LLVM_WINDOWS_DIR=${XBE_LLVM_WINDOWS_DIR} does not hold clang.exe and lld-link.exe")
endif()

# msvcp140.dll, vcruntime140.dll and vcruntime140_1.dll come from the package of the Visual Studio installer that holds
# VC\Redist\MSVC\<version>\x64\Microsoft.VC143.CRT, the folder release.bat copies them from on a Windows PC. The
# package is a zip file. Its address and hash are those of Microsoft.VC.14.44.17.14.CRT.Redist.X64.base in the Visual
# Studio 2022 17.14 manifest (https://aka.ms/vs/17/release/channel), which is also where xwin gets the CRT libraries of
# the sysroot. XBE_VCRUNTIME_DIR names a folder that already holds the three DLLs, and then nothing is downloaded and
# the sysroot is not checked.
set(XBE_VCRUNTIME_VERSION 14.44.17.14)
set(XBE_VCRUNTIME_PACKAGE Microsoft.VC.${XBE_VCRUNTIME_VERSION}.CRT.Redist.X64.base.vsix)
set(XBE_VCRUNTIME_SHA256 4aaf54db0bfc9435f7c3660e1a00237a4b556042bfeea64bde44c2e0194e6ee5)
set(XBE_VCRUNTIME_NAMES msvcp140.dll vcruntime140.dll vcruntime140_1.dll)
if(NOT XBE_VCRUNTIME_DIR)
    # Microsoft supports runtime DLLs that are as new as the libraries an executable is linked with or newer, and not
    # older ones. So the configure step stops when the sysroot's CRT, read from its crtversion.h, is of a later minor
    # version than the pinned package.
    string(REGEX REPLACE "^14\\.([0-9]+)\\..*$" "\\1" vcruntime_minor ${XBE_VCRUNTIME_VERSION})
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("
        #include <crtversion.h>
        #if _VC_CRT_MAJOR_VERSION != 14 || _VC_CRT_MINOR_VERSION > ${vcruntime_minor}
        #error the CRT of the sysroot is newer than the runtime DLLs
        #endif
        int main() { return 0; }" XBE_SYSROOT_CRT_FITS_RUNTIME_14_${vcruntime_minor})
    if(NOT XBE_SYSROOT_CRT_FITS_RUNTIME_14_${vcruntime_minor})
        # not kept, so the next configure checks the sysroot again
        unset(XBE_SYSROOT_CRT_FITS_RUNTIME_14_${vcruntime_minor} CACHE)
        message(FATAL_ERROR "The Visual C++ libraries of the Windows sysroot are newer than 14.${vcruntime_minor}, "
            "the version of the runtime DLLs in ${XBE_VCRUNTIME_PACKAGE}. Move XBE_VCRUNTIME_VERSION and "
            "XBE_VCRUNTIME_SHA256 in ${CMAKE_CURRENT_LIST_FILE} to the package of the sysroot's version, or pass "
            "-DXBE_VCRUNTIME_DIR=<folder with the three DLLs of that version>.")
    endif()
    # the version is in the folder name, so a build folder made before the pin moved does not keep the old DLLs
    set(XBE_VCRUNTIME_DIR ${CMAKE_BINARY_DIR}/_deps/vcruntime-${XBE_VCRUNTIME_VERSION})
    set(vcruntime_missing FALSE)
    foreach(name ${XBE_VCRUNTIME_NAMES})
        if(NOT EXISTS ${XBE_VCRUNTIME_DIR}/${name})
            set(vcruntime_missing TRUE)
        endif()
    endforeach()
    if(vcruntime_missing)
        set(vcruntime_archive ${CMAKE_BINARY_DIR}/_deps/${XBE_VCRUNTIME_PACKAGE})
        message(STATUS "Downloading ${XBE_VCRUNTIME_PACKAGE} for the Visual C++ runtime DLLs")
        file(DOWNLOAD
            https://download.visualstudio.microsoft.com/download/pr/45d3b8dd-bced-4b37-9974-142f748d710c/${XBE_VCRUNTIME_SHA256}/${XBE_VCRUNTIME_PACKAGE}
            ${vcruntime_archive} EXPECTED_HASH SHA256=${XBE_VCRUNTIME_SHA256})
        set(vcruntime_patterns)
        foreach(name ${XBE_VCRUNTIME_NAMES})
            list(APPEND vcruntime_patterns "*/x64/Microsoft.VC143.CRT/${name}")
        endforeach()
        file(REMOVE_RECURSE ${XBE_VCRUNTIME_DIR}.tmp)
        file(ARCHIVE_EXTRACT INPUT ${vcruntime_archive} DESTINATION ${XBE_VCRUNTIME_DIR}.tmp PATTERNS ${vcruntime_patterns})
        file(MAKE_DIRECTORY ${XBE_VCRUNTIME_DIR})
        foreach(name ${XBE_VCRUNTIME_NAMES})
            file(GLOB_RECURSE vcruntime_file ${XBE_VCRUNTIME_DIR}.tmp/${name})
            list(LENGTH vcruntime_file vcruntime_count)
            if(NOT vcruntime_count EQUAL 1)
                message(FATAL_ERROR "${XBE_VCRUNTIME_PACKAGE} holds ${vcruntime_count} files named ${name}, not one")
            endif()
            file(COPY ${vcruntime_file} DESTINATION ${XBE_VCRUNTIME_DIR})
        endforeach()
        file(REMOVE_RECURSE ${XBE_VCRUNTIME_DIR}.tmp)
        file(REMOVE ${vcruntime_archive})
    endif()
endif()
set(XBE_VCRUNTIME_DLLS)
foreach(name ${XBE_VCRUNTIME_NAMES})
    if(NOT EXISTS ${XBE_VCRUNTIME_DIR}/${name})
        message(FATAL_ERROR "XBE_VCRUNTIME_DIR=${XBE_VCRUNTIME_DIR} does not hold ${name}")
    endif()
    list(APPEND XBE_VCRUNTIME_DLLS ${XBE_VCRUNTIME_DIR}/${name})
endforeach()

# The build runs xbe_recomp on the xbe, so it needs one for this machine. cmake/host-tools is built as a project of its
# own with the host's clang and no toolchain file, from the Zydis and toml++ sources this build already fetched.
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

# code.lib is made by llvm-lib, the program that lld-link.exe /lib runs on a Windows host
find_program(XBE_LLVM_LIB llvm-lib HINTS ${XBE_LLVM_BIN} REQUIRED)
