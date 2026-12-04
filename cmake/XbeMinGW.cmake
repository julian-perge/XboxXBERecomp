# The Windows target built with MinGW, in MSYS2's UCRT64 shell: clang for x86_64-w64-windows-gnu, ld.lld and the
# MinGW import libraries, with nothing from Visual Studio. XbeRecomp.cmake includes this file for such a build. It finds
# llvm-dlltool, which makes code.lib, and fills the compiler folder with clang.exe and ld.lld.exe of the toolchain that
# builds this. MSYS2 builds both against DLLs of its own, such as libLLVM, so the compiler folder gets those too.
#
# compiler_files also runs this file as a script (cmake -P), with CLANG, LINKER, OBJDUMP and DESTINATION set. It then
# copies the two programs to DESTINATION, and each DLL they load from their own folder, and the DLLs those load in
# turn. A DLL that is not in that folder is a part of Windows.
if(CMAKE_SCRIPT_MODE_FILE)
    # cmake -P runs a script with no policies set, and the if(IN_LIST) below needs CMP0057
    cmake_minimum_required(VERSION 3.25)
    get_filename_component(bin ${CLANG} DIRECTORY)
    set(queue ${CLANG} ${LINKER})
    set(seen)
    while(queue)
        list(POP_FRONT queue program)
        get_filename_component(name ${program} NAME)
        file(COPY_FILE ${program} ${DESTINATION}/${name} ONLY_IF_DIFFERENT)
        execute_process(COMMAND ${OBJDUMP} -p ${program} OUTPUT_VARIABLE headers COMMAND_ERROR_IS_FATAL ANY)
        string(REGEX MATCHALL "DLL Name: [^\r\n]+" imports "${headers}")
        foreach(import ${imports})
            string(REPLACE "DLL Name: " "" dll "${import}")
            string(TOLOWER "${dll}" key)
            if(EXISTS ${bin}/${dll} AND NOT key IN_LIST seen)
                list(APPEND seen ${key})
                list(APPEND queue ${bin}/${dll})
            endif()
        endforeach()
    endwhile()
    return()
endif()

include_guard(GLOBAL)
find_program(XBE_DLLTOOL llvm-dlltool HINTS ${XBE_LLVM_BIN} NO_DEFAULT_PATH REQUIRED)
find_program(XBE_LD_LLD ld.lld HINTS ${XBE_LLVM_BIN} NO_DEFAULT_PATH REQUIRED)
if(NOT CMAKE_OBJDUMP)
    message(FATAL_ERROR "CMake found no objdump beside ${CMAKE_CXX_COMPILER}")
endif()
set(XBE_COMPILER_PROGRAMS)
set(XBE_COPY_COMPILER_PROGRAMS COMMAND ${CMAKE_COMMAND} -DCLANG=${XBE_LLVM_BIN}/clang.exe -DLINKER=${XBE_LD_LLD}
    -DOBJDUMP=${CMAKE_OBJDUMP} -DDESTINATION=${XBE_COMPILER_DIR} -P ${CMAKE_CURRENT_LIST_FILE})
