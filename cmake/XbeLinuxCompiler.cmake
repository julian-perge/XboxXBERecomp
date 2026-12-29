# clang and ld.lld for the compiler folder of a Linux build (runtime/app/game_code_sdl.cpp runs them on the player's
# machine). Both come from LLVM's Linux release, at the version of the Windows compiler folder, so a package does not
# depend on the LLVM of the machine that built it. The two programs need only glibc 2.34, libstdc++, libgcc_s and libz
# of the system, which the game needs too. All build folders of a user share one copy, in $XDG_CACHE_HOME/xbe-recomp or
# ~/.cache/xbe-recomp. XBE_LLVM_LINUX_DIR names a folder that already holds clang and ld.lld, and then nothing is
# downloaded: the bin folder of an installed LLVM is such a folder.
include_guard(GLOBAL)

set(XBE_LLVM_LINUX_VERSION 23.1.7)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(llvm_name LLVM-${XBE_LLVM_LINUX_VERSION}-Linux-X64)
    set(llvm_sha256 bfee2ae6c504a25959214f4af7bfaa7e29b4aaef54f98f59daa3385449c5baf0)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(llvm_name LLVM-${XBE_LLVM_LINUX_VERSION}-Linux-ARM64)
    set(llvm_sha256 c857d14fc85529a275f37299592886b6e15054200c33694527a07f34fc216260)
elseif(NOT XBE_LLVM_LINUX_DIR)
    message(FATAL_ERROR "LLVM has no Linux release for ${CMAKE_SYSTEM_PROCESSOR}. Pass "
        "-DXBE_LLVM_LINUX_DIR=<folder with clang and ld.lld> for the compiler folder.")
endif()
if(NOT XBE_LLVM_LINUX_DIR)
    set(llvm_cache $ENV{XDG_CACHE_HOME})
    if(NOT llvm_cache)
        set(llvm_cache $ENV{HOME}/.cache)
    endif()
    string(APPEND llvm_cache /xbe-recomp)
    set(XBE_LLVM_LINUX_DIR ${llvm_cache}/${llvm_name})
    # a second build folder that is configured at the same time waits here, and then finds the finished copy
    file(LOCK ${llvm_cache}/${llvm_name}.lock)
    if(NOT EXISTS ${XBE_LLVM_LINUX_DIR}/clang OR NOT EXISTS ${XBE_LLVM_LINUX_DIR}/ld.lld)
        # CMake cannot unpack this archive itself: it is compressed with a 2 GB zstd window, which CMake refuses
        find_program(XBE_ZSTD zstd REQUIRED)
        find_program(XBE_TAR tar REQUIRED)
        set(llvm_archive ${llvm_cache}/${llvm_name}.tar.zst)
        message(STATUS "Downloading ${llvm_name}.tar.zst (1.2 GB) for the compiler folder")
        file(DOWNLOAD
            https://github.com/llvm/llvm-project/releases/download/llvmorg-${XBE_LLVM_LINUX_VERSION}/${llvm_name}.tar.zst
            ${llvm_archive} EXPECTED_HASH SHA256=${llvm_sha256})
        # into a folder beside the final one, so a stopped unpack leaves no half-written clang behind
        file(REMOVE_RECURSE ${XBE_LLVM_LINUX_DIR}.tmp)
        file(MAKE_DIRECTORY ${XBE_LLVM_LINUX_DIR}.tmp)
        # the archive's clang and ld.lld are links to these two files
        execute_process(
            COMMAND ${XBE_ZSTD} -d --long=31 -c ${llvm_archive}
            COMMAND ${XBE_TAR} -x -f - -C ${XBE_LLVM_LINUX_DIR}.tmp --strip-components=2
                    ${llvm_name}/bin/clang-23 ${llvm_name}/bin/lld
            COMMAND_ERROR_IS_FATAL ANY)
        file(RENAME ${XBE_LLVM_LINUX_DIR}.tmp/clang-23 ${XBE_LLVM_LINUX_DIR}.tmp/clang)
        file(RENAME ${XBE_LLVM_LINUX_DIR}.tmp/lld ${XBE_LLVM_LINUX_DIR}.tmp/ld.lld)
        file(REMOVE_RECURSE ${XBE_LLVM_LINUX_DIR})
        file(RENAME ${XBE_LLVM_LINUX_DIR}.tmp ${XBE_LLVM_LINUX_DIR})
        file(REMOVE ${llvm_archive})
    endif()
    file(LOCK ${llvm_cache}/${llvm_name}.lock RELEASE)
elseif(NOT EXISTS ${XBE_LLVM_LINUX_DIR}/clang OR NOT EXISTS ${XBE_LLVM_LINUX_DIR}/ld.lld)
    message(FATAL_ERROR "XBE_LLVM_LINUX_DIR=${XBE_LLVM_LINUX_DIR} does not hold clang and ld.lld")
endif()
