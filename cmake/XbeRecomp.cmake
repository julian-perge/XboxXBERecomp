# Original Xbox static recompilation: xbe_recomp, the host runtime and add_xbe_image()
include_guard(GLOBAL)

get_filename_component(XBE_SDK_DIR ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
# build scripts find the SDK's xdk folder and THIRD_PARTY.txt through this
file(TO_NATIVE_PATH "${XBE_SDK_DIR}" XBE_SDK_DIR_NATIVE)
file(WRITE ${CMAKE_BINARY_DIR}/sdk_dir.txt "${XBE_SDK_DIR_NATIVE}\n")

include(FetchContent)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis GIT_REPOSITORY https://github.com/zyantific/zydis.git GIT_TAG v4.1.1 GIT_SHALLOW TRUE)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0 GIT_SHALLOW TRUE)
if(WIN32)
    set(XBE_IMGUI_TAG v1.91.0)
else()
    # the SDL3 platform backend of 1.91.0 is older than SDL 3.4 and does not compile against it
    set(XBE_IMGUI_TAG v1.91.9b)
endif()
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG ${XBE_IMGUI_TAG} GIT_SHALLOW TRUE)
# SDL3 for controllers, static so it links into the exe
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
# the launcher (runtime/launcher) and the first-start window off Windows draw through SDL's renderer
set(SDL_RENDER ON CACHE BOOL "" FORCE)
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
# guest threads read the pads, which SDL's debug-only main thread checks reject
set(SDL_ASSERTIONS release CACHE STRING "" FORCE)
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.4.16 GIT_SHALLOW TRUE)
# the Vulkan renderer loads vulkan-1.dll at run time: the headers alone
FetchContent_Declare(vulkan_headers GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git GIT_TAG v1.4.304
    GIT_SHALLOW TRUE)
# DXC as Microsoft releases it: SPIR-V for Vulkan, which the Windows SDK's build leaves out
FetchContent_Declare(dxc
    URL https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.8.2505.1/dxc_2025_07_14.zip
    URL_HASH SHA256=9ad895a6b039e3a8f8c22a1009f866800b840a74b50db9218d13319e215ea8a4
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
# The launcher: RmlUi on SDL's renderer, its fonts through FreeType. FreeType is built here without the libraries it can
# use for compressed fonts, and RmlUi finds it through the alias below.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype GIT_REPOSITORY https://github.com/freetype/freetype.git GIT_TAG VER-2-14-3 GIT_SHALLOW TRUE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_FONT_ENGINE freetype CACHE STRING "" FORCE)
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
set(RMLUI_SVG_PLUGIN OFF CACHE BOOL "" FORCE)
set(RMLUI_LOTTIE_PLUGIN OFF CACHE BOOL "" FORCE)
set(RMLUI_HARFBUZZ_SAMPLE OFF CACHE BOOL "" FORCE)
set(RMLUI_THIRDPARTY_CONTAINERS ON CACHE BOOL "" FORCE)
FetchContent_Declare(rmlui GIT_REPOSITORY https://github.com/mikke89/RmlUi.git GIT_TAG 6.3 GIT_SHALLOW TRUE)
if(WIN32)
FetchContent_MakeAvailable(zydis tomlplusplus imgui SDL3 vulkan_headers dxc)
# the shader compiler the Vulkan renderer runs, dxcompiler.dll and dxil.dll: the release's unless XBE_DXC_DIR says
if(NOT XBE_DXC_DIR)
    set(XBE_DXC_DIR ${dxc_SOURCE_DIR}/bin/x64)
endif()
else()
# Microsoft's DXC release holds Windows binaries only. Off Windows the Vulkan renderer compiles its HLSL with glslang.
FetchContent_MakeAvailable(zydis tomlplusplus imgui SDL3 vulkan_headers)
endif()
set(XBE_SHARED_LIBS ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_DISABLE_FIND_PACKAGE_Freetype TRUE)
FetchContent_MakeAvailable(freetype)
if(NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype)
endif()
FetchContent_MakeAvailable(rmlui)
set(BUILD_SHARED_LIBS ${XBE_SHARED_LIBS})
# stb_image and stb_image_write decode the skin's pictures and save the test screenshots. The Barlow fonts are the
# launcher's own type. Each file is pinned by its hash.
set(XBE_LAUNCHER_DOWNLOADS ${CMAKE_BINARY_DIR}/_deps/launcher)
set(stb_url https://raw.githubusercontent.com/nothings/stb/6b5799bae8a1fe3792691ef4b72ae26434c3e799)
set(fonts_url https://raw.githubusercontent.com/google/fonts/4662aa00aa3cbe69de11428b65ead922c2ab9683/ofl)
foreach(download
        "${stb_url}/stb_image.h|stb/stb_image.h|dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020"
        "${stb_url}/stb_image_write.h|stb/stb_image_write.h|5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b"
        "${fonts_url}/barlow/Barlow-Regular.ttf|fonts/Barlow-Regular.ttf|95aa02c7c43096e0dd44d787ba6216864a67157e402adab59b35572e0c1577ea"
        "${fonts_url}/barlow/Barlow-SemiBold.ttf|fonts/Barlow-SemiBold.ttf|86577cb32f8abe3673db53ca0f4221e6856751a4f6730c867e00f720f8bb1fc5"
        "${fonts_url}/barlow/Barlow-Bold.ttf|fonts/Barlow-Bold.ttf|84e6a4d61e7c3e21f3c50ea6a4f7e5303a3467864c038be6ea3759bab8d547f9"
        "${fonts_url}/barlowcondensed/BarlowCondensed-SemiBold.ttf|fonts/BarlowCondensed-SemiBold.ttf|7b619d14bc2327509a9ef32b0890f709626f7ecc9ff61191c2a4314c5499d2d9"
        "${fonts_url}/barlowcondensed/BarlowCondensed-Bold.ttf|fonts/BarlowCondensed-Bold.ttf|e476562ec9c1e16cf16475895b511f08c804f438cc9a9f80a44ea50a0eeb5b65"
        "${fonts_url}/barlow/OFL.txt|fonts/OFL.txt|186d750eb496a4c17a76385f82be6aea2ac1cf2de074a811d63786cf374ea73f")
    string(REPLACE "|" ";" parts "${download}")
    list(GET parts 0 url)
    list(GET parts 1 name)
    list(GET parts 2 hash)
    set(path ${XBE_LAUNCHER_DOWNLOADS}/${name})
    if(EXISTS ${path})
        file(SHA256 ${path} have)
    endif()
    if(NOT EXISTS ${path} OR NOT have STREQUAL hash)
        file(DOWNLOAD ${url} ${path} EXPECTED_HASH SHA256=${hash} TLS_VERIFY ON)
    endif()
    unset(have)
endforeach()
set(XBE_LAUNCHER_FONTS
    ${XBE_LAUNCHER_DOWNLOADS}/fonts/Barlow-Regular.ttf ${XBE_LAUNCHER_DOWNLOADS}/fonts/Barlow-SemiBold.ttf
    ${XBE_LAUNCHER_DOWNLOADS}/fonts/Barlow-Bold.ttf ${XBE_LAUNCHER_DOWNLOADS}/fonts/BarlowCondensed-SemiBold.ttf
    ${XBE_LAUNCHER_DOWNLOADS}/fonts/BarlowCondensed-Bold.ttf)
file(GLOB XBE_LAUNCHER_SKIN CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/launcher/skin/*)
if(NOT WIN32)
if(APPLE)
    # A build with no deployment target runs only on the macOS version of the machine that built it. project() reads
    # the variable, so the game's CMakeLists.txt sets it before that call.
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        message(FATAL_ERROR "CMAKE_OSX_DEPLOYMENT_TARGET is not set. Set it before project(), for example "
            "set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0 CACHE STRING \"\").")
    endif()
    if(CMAKE_VERSION VERSION_LESS 3.28)
        message(FATAL_ERROR "The macOS build needs CMake 3.28 or newer: it builds glslang with EXCLUDE_FROM_ALL of "
            "FetchContent_Declare.")
    endif()
    # glslang and SPIRV-Tools from source, linked statically. Homebrew's glslang is a shared library that the executable
    # would load from /opt/homebrew by its full path, and a cross build has no Homebrew. The SPIRV-Tools and
    # SPIRV-Headers commits are those that known_good.json of this glslang release names.
    set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
    set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
    set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
    set(SPIRV_HEADERS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_HEADERS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
    set(ENABLE_OPT ON CACHE BOOL "" FORCE)
    set(ALLOW_EXTERNAL_SPIRV_TOOLS ON CACHE BOOL "" FORCE)
    # EXCLUDE_FROM_ALL: only the libraries the executable links are built, not every target of the three projects.
    FetchContent_Declare(spirv_headers GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
        GIT_TAG fb1379425b16e58dcbdda7be0f8604a7f5cdce78 EXCLUDE_FROM_ALL)
    FetchContent_Declare(spirv_tools GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Tools.git
        GIT_TAG bae21b0eccf2959ae63addd37723403a30eb1070 EXCLUDE_FROM_ALL)
    FetchContent_Declare(glslang GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git GIT_TAG 16.7.0
        GIT_SHALLOW TRUE EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(spirv_headers spirv_tools glslang)
    set(XBE_GLSLANG_LIBS glslang SPIRV glslang-default-resource-limits)
    # an installed glslang has its SPIRV headers in glslang/SPIRV, where gpu/spirv.cpp includes them from
    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/glslang-include/glslang)
    file(CREATE_LINK ${glslang_SOURCE_DIR}/SPIRV ${CMAKE_BINARY_DIR}/glslang-include/glslang/SPIRV SYMBOLIC)
    set(XBE_GLSLANG_INCLUDE ${glslang_SOURCE_DIR} ${CMAKE_BINARY_DIR}/glslang-include)
    set(XBE_GLSLANG_DEPS)
else()
    find_library(XBE_GLSLANG glslang REQUIRED)
    find_library(XBE_SPIRV SPIRV REQUIRED)
    find_library(XBE_GLSLANG_RES glslang-default-resource-limits REQUIRED)
    find_path(XBE_GLSLANG_INCLUDE glslang/Public/ShaderLang.h REQUIRED)
    set(XBE_GLSLANG_LIBS ${XBE_GLSLANG} ${XBE_SPIRV} ${XBE_GLSLANG_RES})
    # A static glslang (Fedora) leaves its calls into SPIRV-Tools for the executable to resolve.
    set(XBE_GLSLANG_DEPS)
    if(XBE_GLSLANG MATCHES "\\.a$")
        find_library(XBE_SPIRV_TOOLS_OPT SPIRV-Tools-opt REQUIRED)
        find_library(XBE_SPIRV_TOOLS SPIRV-Tools REQUIRED)
        set(XBE_GLSLANG_DEPS ${XBE_SPIRV_TOOLS_OPT} ${XBE_SPIRV_TOOLS})
    endif()
endif()
find_package(ZLIB REQUIRED)
if(APPLE)
    # SDL looks for the Vulkan loader by file name in the default library paths, and Homebrew's lib folder is not one.
    # The executable does not link the loader: it opens this path at run time. A build machine without the loader, such
    # as a cross build, takes the path that Homebrew gives it on an Apple Silicon Mac.
    find_library(XBE_VULKAN_LOADER vulkan)
    if(NOT XBE_VULKAN_LOADER)
        set(XBE_VULKAN_LOADER /opt/homebrew/lib/libvulkan.dylib)
    endif()
    set_source_files_properties(${XBE_SDK_DIR}/runtime/app/main_sdl.cpp PROPERTIES
        COMPILE_DEFINITIONS "XBE_VULKAN_LIBRARY=\"${XBE_VULKAN_LOADER}\"")
endif()
endif()

# What the game needs to build its code on the player's PC (runtime/app/game_code.cpp), beside the executables: the
# recompiler, clang and lld from the toolchain building this (from LLVM's Windows release in a cross build), the game's
# configs, the XDK layouts they include and the headers the generated code includes. Off Windows
# (runtime/app/game_code_sdl.cpp) the folder also holds how to compile and link the code and each executable's
# <exe>_host.cpp. A Linux build puts clang and ld.lld of LLVM's Linux release in it. A macOS build puts no compiler in
# it, because the player's Mac has Apple's Command Line Tools.
set(XBE_COMPILER_DIR ${CMAKE_BINARY_DIR}/compiler)
get_filename_component(XBE_LLVM_BIN ${CMAKE_CXX_COMPILER} DIRECTORY)
# A Windows host and a cross build (cmake/XbeWindowsCross.cmake) differ in the xbe_recomp the build runs, the program
# that makes code.lib and the source of the compiler folder's programs. A cross build also puts the Visual C++ runtime
# DLLs beside the executables and in the compiler folder. On a Windows host release.bat adds them in both places when
# it packs the zip.
if(WIN32 AND CMAKE_HOST_WIN32)
    set(XBE_RECOMP_RUN xbe_recomp)
    set(XBE_RECOMP_RUN_DEPENDS xbe_recomp)
    if(MINGW)
        include(${CMAKE_CURRENT_LIST_DIR}/XbeMinGW.cmake)
    else()
        set(XBE_MAKE_IMPORT_LIB ${XBE_LLVM_BIN}/lld-link.exe /lib)
        set(XBE_COMPILER_PROGRAMS ${XBE_LLVM_BIN}/clang.exe ${XBE_LLVM_BIN}/lld-link.exe)
    endif()
    set(XBE_VCRUNTIME_DLLS)
elseif(WIN32)
    include(${CMAKE_CURRENT_LIST_DIR}/XbeWindowsCross.cmake)
    set(XBE_RECOMP_RUN ${XBE_HOST_RECOMP})
    set(XBE_RECOMP_RUN_DEPENDS xbe_host_tools ${XBE_HOST_RECOMP})
    set(XBE_MAKE_IMPORT_LIB ${XBE_LLVM_LIB})
    # xbe_recomp.exe imports msvcp140.dll and vcruntime140.dll, and msvcp140.dll imports vcruntime140_1.dll. On a PC
    # without the Visual C++ redistributable, Windows finds them only beside the exe it starts.
    set(XBE_COMPILER_PROGRAMS ${XBE_LLVM_WINDOWS_DIR}/clang.exe ${XBE_LLVM_WINDOWS_DIR}/lld-link.exe
        ${XBE_VCRUNTIME_DLLS})
else()
    # a cross build runs an xbe_recomp of the machine that builds, as the Windows cross build does
    if(CMAKE_CROSSCOMPILING)
        include(${CMAKE_CURRENT_LIST_DIR}/XbeHostTools.cmake)
        set(XBE_RECOMP_RUN ${XBE_HOST_RECOMP})
        set(XBE_RECOMP_RUN_DEPENDS xbe_host_tools ${XBE_HOST_RECOMP})
    else()
        set(XBE_RECOMP_RUN xbe_recomp)
        set(XBE_RECOMP_RUN_DEPENDS xbe_recomp)
    endif()
    set(XBE_COPY_COMPILER_PROGRAMS)
    # The game code library, here and on the player's machine: optimized, hidden but for the tables it exports, and
    # compiled against the freestanding headers alone, so the player's machine needs no C or C++ headers.
    set(XBE_CODE_COMPILE_OPTIONS -O2 -fno-strict-aliasing -fvisibility=hidden -nostdinc -nostdinc++ -w)
    if(APPLE)
        list(LENGTH CMAKE_OSX_ARCHITECTURES code_arch_count)
        if(code_arch_count GREATER 1)
            message(FATAL_ERROR "CMAKE_OSX_ARCHITECTURES names ${code_arch_count} architectures. The game code library "
                "is built for one, so build each architecture on its own.")
        endif()
        if(CMAKE_OSX_ARCHITECTURES)
            list(GET CMAKE_OSX_ARCHITECTURES 0 code_arch)
        else()
            set(code_arch ${CMAKE_SYSTEM_PROCESSOR})
        endif()
        set(code_target -arch ${code_arch} -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
        set(XBE_CODE_LINK_OPTIONS)
        set(code_link -dynamiclib ${code_target})
    else()
        include(${CMAKE_CURRENT_LIST_DIR}/XbeLinuxCompiler.cmake)
        set(XBE_COPY_COMPILER_PROGRAMS COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_LLVM_LINUX_DIR}/clang
            ${XBE_LLVM_LINUX_DIR}/ld.lld ${XBE_SDK_DIR}/tools/LLVM-LICENSE.txt ${XBE_COMPILER_DIR})
        set(code_target)
        # On 64-bit Arm clang calls helper functions for atomic operations, which are in a static library of the
        # system's compiler that the player's machine does not have.
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
            list(APPEND XBE_CODE_COMPILE_OPTIONS -mno-outline-atomics)
        endif()
        # Without the C library: the player's machine has no files to link against. The library's calls into the C
        # and C++ runtime resolve against the libraries the executable has loaded.
        set(XBE_CODE_LINK_OPTIONS -nostdlib)
        set(code_link -shared -nostdlib -fuse-ld=lld)
    endif()
    # The player's machine compiles with the flags of this build (the presets' -ffp-contract=off or -march=x86-64-v2),
    # so the game computes there what it computes here. The two files are clang response files.
    separate_arguments(code_build_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
    set(code_compile ${code_target} -std=c++20 ${code_build_flags} ${XBE_CODE_COMPILE_OPTIONS} -fPIC -DNDEBUG -DX86_GAME_CODE)
    list(JOIN code_compile "\n" code_compile)
    list(JOIN code_link "\n" code_link)
    file(CONFIGURE OUTPUT ${XBE_COMPILER_DIR}/clang_compile.txt CONTENT "${code_compile}\n" @ONLY)
    file(CONFIGURE OUTPUT ${XBE_COMPILER_DIR}/clang_link.txt CONTENT "${code_link}\n" @ONLY)
endif()
file(GLOB XBE_GAME_CONFIGS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/config/*.toml)
set(XBE_COMPILER_HEADERS ${XBE_SDK_DIR}/runtime/cpu/x86_ops.h ${XBE_SDK_DIR}/runtime/cpu/x86_context.h)
file(GLOB XBE_FREESTANDING_HEADERS CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/cpu/freestanding/*)
file(GLOB XBE_LAYOUTS CONFIGURE_DEPENDS ${XBE_SDK_DIR}/xdk/*/layout.toml)
set(XBE_COPY_LAYOUTS)
foreach(layout ${XBE_LAYOUTS})
    get_filename_component(build_dir ${layout} DIRECTORY)
    get_filename_component(build ${build_dir} NAME)
    list(APPEND XBE_COPY_LAYOUTS COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}/xdk/${build}
         COMMAND ${CMAKE_COMMAND} -E copy_if_different ${layout} ${XBE_COMPILER_DIR}/xdk/${build})
endforeach()
if(WIN32)
add_custom_target(compiler_files ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}/config ${XBE_COMPILER_DIR}/include/cpu
            ${XBE_COMPILER_DIR}/include/freestanding
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_COMPILER_PROGRAMS}
            ${XBE_SDK_DIR}/tools/LLVM-LICENSE.txt ${XBE_COMPILER_DIR}
    ${XBE_COPY_COMPILER_PROGRAMS}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_GAME_CONFIGS} ${XBE_COMPILER_DIR}/config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_COMPILER_HEADERS} ${XBE_COMPILER_DIR}/include/cpu
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_FREESTANDING_HEADERS} ${XBE_COMPILER_DIR}/include/freestanding
    ${XBE_COPY_LAYOUTS}
    VERBATIM)
else()
add_custom_target(compiler_files ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${XBE_COMPILER_DIR}/config ${XBE_COMPILER_DIR}/include/cpu
            ${XBE_COMPILER_DIR}/include/freestanding
    ${XBE_COPY_COMPILER_PROGRAMS}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_GAME_CONFIGS} ${XBE_COMPILER_DIR}/config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_COMPILER_HEADERS} ${XBE_SDK_DIR}/runtime/cpu/x86_binding.h
            ${XBE_COMPILER_DIR}/include/cpu
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_FREESTANDING_HEADERS} ${XBE_COMPILER_DIR}/include/freestanding
    ${XBE_COPY_LAYOUTS}
    VERBATIM)
endif()

# x86 to C++ recompiler
file(GLOB XBE_RECOMP_SOURCES CONFIGURE_DEPENDS ${XBE_SDK_DIR}/tools/recomp/*.cpp)
add_executable(xbe_recomp ${XBE_RECOMP_SOURCES})
set_target_properties(xbe_recomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${XBE_COMPILER_DIR})
target_include_directories(xbe_recomp PRIVATE ${XBE_SDK_DIR}/runtime ${XBE_SDK_DIR}/tools/recomp)
target_compile_definitions(xbe_recomp PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(xbe_recomp PRIVATE Zydis tomlplusplus::tomlplusplus)
if(NOT CMAKE_HOST_WIN32)
    # a cross build runs the host's xbe_recomp, so only the compiler folder asks for the one of the target
    add_dependencies(compiler_files xbe_recomp)
endif()

# XDK signature scanner that writes a new title's config
add_executable(xbe_symbols ${XBE_SDK_DIR}/tools/symbols/main.cpp)
target_include_directories(xbe_symbols PRIVATE ${XBE_SDK_DIR}/runtime)
target_compile_definitions(xbe_symbols PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(xbe_symbols PRIVATE Zydis tomlplusplus::tomlplusplus)
if(MINGW)
    # MinGW's C++ runtime, libgcc and winpthread linked in, so the programs load no DLL of MSYS2
    target_link_options(xbe_recomp PRIVATE -static)
    target_link_options(xbe_symbols PRIVATE -static)
endif()

set(XBE_IMGUI_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
if(WIN32)
    list(APPEND XBE_IMGUI_SOURCES
        ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
else()
    list(APPEND XBE_IMGUI_SOURCES
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
endif()

file(GLOB XBE_RUNTIME_SOURCES CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/*/*.cpp)
# Sources of one host only. The SDL window, SDL audio and the PNG decoder of the splash stand in for the Win32 window,
# XAudio2 and WIC, and app/game_code_sdl.cpp for the first-start game code build of app/game_code.cpp. Direct3D exists
# on Windows only.
set(XBE_WINDOWS_ONLY_SOURCES
    ${XBE_SDK_DIR}/runtime/app/main.cpp
    ${XBE_SDK_DIR}/runtime/app/game_code.cpp
    ${XBE_SDK_DIR}/runtime/audio/xaudio2.cpp
    ${XBE_SDK_DIR}/runtime/gpu/d3d11.cpp
    ${XBE_SDK_DIR}/runtime/gpu/d3d12.cpp)
set(XBE_SDL_ONLY_SOURCES
    ${XBE_SDK_DIR}/runtime/app/main_sdl.cpp
    ${XBE_SDK_DIR}/runtime/app/game_code_sdl.cpp
    ${XBE_SDK_DIR}/runtime/app/image_decode.cpp
    ${XBE_SDK_DIR}/runtime/audio/sdl_audio.cpp
    ${XBE_SDK_DIR}/runtime/core/host.cpp)
if(WIN32)
    list(REMOVE_ITEM XBE_RUNTIME_SOURCES ${XBE_SDL_ONLY_SOURCES})
else()
    list(REMOVE_ITEM XBE_RUNTIME_SOURCES ${XBE_WINDOWS_ONLY_SOURCES})
endif()
# SDL's headers go to the input code and the launcher alone (it is linked LINK_ONLY)
set(XBE_LAUNCHER_SOURCES ${rmlui_SOURCE_DIR}/Backends/RmlUi_Platform_SDL.cpp)
file(GLOB XBE_LAUNCHER_OWN_SOURCES CONFIGURE_DEPENDS ${XBE_SDK_DIR}/runtime/launcher/*.cpp)
set_source_files_properties(${XBE_SDK_DIR}/runtime/core/input.cpp ${XBE_LAUNCHER_OWN_SOURCES} ${XBE_LAUNCHER_SOURCES}
    PROPERTIES INCLUDE_DIRECTORIES "${sdl3_SOURCE_DIR}/include")
set_source_files_properties(${XBE_LAUNCHER_OWN_SOURCES} ${XBE_LAUNCHER_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS RMLUI_SDL_VERSION_MAJOR=3)

# The launcher's files go into the executable: the SDK's skin and fonts as sdk/<name>, and the game's launcher folder as
# game/<name>, which a file of the same name in <exe folder>/launcher replaces at run time.
function(xbe_launcher_files target)
    set(out ${CMAKE_CURRENT_BINARY_DIR}/${target}_launcher_files.cpp)
    file(GLOB_RECURSE game_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/launcher/*)
    set(entries)
    foreach(f ${XBE_LAUNCHER_SKIN})
        get_filename_component(name ${f} NAME)
        list(APPEND entries "sdk/${name}=${f}")
    endforeach()
    foreach(f ${XBE_LAUNCHER_FONTS})
        get_filename_component(name ${f} NAME)
        list(APPEND entries "sdk/fonts/${name}=${f}")
    endforeach()
    foreach(f ${game_files})
        file(RELATIVE_PATH name ${CMAKE_CURRENT_SOURCE_DIR}/launcher ${f})
        list(APPEND entries "game/${name}=${f}")
    endforeach()
    set(list_file ${CMAKE_CURRENT_BINARY_DIR}/${target}_launcher_files.txt)
    list(JOIN entries "\n" entries_text)
    file(CONFIGURE OUTPUT ${list_file} CONTENT "${entries_text}\n" @ONLY)
    add_custom_command(
        OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -DLIST=${list_file} -DOUTPUT=${out} -P ${XBE_SDK_DIR}/cmake/XbeLauncherFiles.cmake
        DEPENDS ${list_file} ${XBE_LAUNCHER_SKIN} ${XBE_LAUNCHER_FONTS} ${game_files}
                ${XBE_SDK_DIR}/cmake/XbeLauncherFiles.cmake
        COMMENT "Embedding the launcher files of ${target}"
        VERBATIM)
    set(${target}_LAUNCHER_FILES ${out} PARENT_SCOPE)
endfunction()

# One executable per recompiled image: the SDK runtime, XBE_HOST_SOURCES shared by every image of the game, and
# src/<game_dir> hooks only this image has. The image's code goes to <target>.dll beside it, which the executable delay
# loads: built here from config/<config> (partitions as that config sets them, library = "<target>.dll"), while a
# release leaves it out and the executable builds it from the player's xbe (runtime/app/game_code.cpp, which compiles
# with the same flags). Expects assets/<xbe> and the config's out = "generated/<game_dir>". At run time the game may be
# a disc image instead.
if(WIN32)
function(add_xbe_image target xbe config partitions game_dir)
    set(GEN ${CMAKE_CURRENT_SOURCE_DIR}/generated/${game_dir})
    set(GEN_SOURCES ${GEN}/x86_func_mapping.cpp)
    math(EXPR last "${partitions} - 1")
    foreach(i RANGE ${last})
        list(APPEND GEN_SOURCES ${GEN}/x86_recomp.${i}.cpp)
    endforeach()
    file(GLOB configs CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/config/*.toml ${XBE_SDK_DIR}/xdk/*/*.toml)
    if(MINGW)
        set(make_import_lib ${XBE_DLLTOOL} -m i386:x86-64 -d ${GEN}/imports.def -l ${GEN}/code.lib)
    else()
        set(make_import_lib ${XBE_MAKE_IMPORT_LIB} /machine:x64 /def:${GEN}/imports.def /out:${GEN}/code.lib)
    endif()
    add_custom_command(
        OUTPUT ${GEN}/codegen.stamp
        BYPRODUCTS ${GEN_SOURCES} ${GEN}/x86_recomp_shared.h ${GEN}/image_symbols.h ${GEN}/hook_exports.h
                   ${GEN}/exports.def ${GEN}/imports.def ${GEN}/code.lib
        COMMAND ${XBE_RECOMP_RUN} config/${config} --xdk ${XBE_SDK_DIR}/xdk
        COMMAND ${make_import_lib}
        COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
        DEPENDS ${XBE_RECOMP_RUN_DEPENDS} ${configs} ${CMAKE_CURRENT_SOURCE_DIR}/assets/${xbe}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Recompiling ${xbe}"
        VERBATIM)
    add_custom_target(recompile_${target} DEPENDS ${GEN}/codegen.stamp)
    file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp)
    # the xbe's SHA-1: the executable checks the game it finds is the release it was made from
    set(xbe_file ${CMAKE_CURRENT_SOURCE_DIR}/assets/${xbe})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${xbe_file})
    file(SHA1 ${xbe_file} xbe_sha1)
    set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
    file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")
    xbe_launcher_files(${target})
    add_executable(${target} WIN32 ${XBE_RUNTIME_SOURCES} ${XBE_HOST_SOURCES} ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH}
        ${XBE_LAUNCHER_SOURCES} ${${target}_LAUNCHER_FILES})
    add_dependencies(${target} recompile_${target} compiler_files)
    # the import library of what the executable exports to its DLL goes to the compiler folder
    set_target_properties(${target} PROPERTIES ENABLE_EXPORTS ON ARCHIVE_OUTPUT_DIRECTORY ${XBE_COMPILER_DIR})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target} SYSTEM PRIVATE ${imgui_SOURCE_DIR} ${XBE_LAUNCHER_DOWNLOADS}/stb
        ${rmlui_SOURCE_DIR}/Backends)
    target_compile_options(${target} PRIVATE -fno-strict-aliasing)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    if(MINGW)
        # MinGW names the import library of xaudio2_9.dll after the DLL, where the Windows SDK has xaudio2.lib. The
        # executable's own import library is <target>.lib, the name app/game_code.cpp links the game code against.
        # -fms-extensions lets clang read the #pragma comment(linker) lines of cpu/dispatch.cpp and hook_exports.h.
        # -municode starts the program at wWinMain, as the Microsoft linker does on its own.
        set(xaudio2 xaudio2_9)
        set_target_properties(${target} PROPERTIES IMPORT_PREFIX "" IMPORT_SUFFIX ".lib")
        target_compile_options(${target} PRIVATE -fms-extensions)
        target_link_options(${target} PRIVATE -fuse-ld=lld -g -static -municode -Wl,--delayload=${target}.dll)
    else()
        set(xaudio2 xaudio2)
        target_link_options(${target} PRIVATE -fuse-ld=lld -g -Wl,/delayload:${target}.dll)
    endif()
    target_link_libraries(${target} PRIVATE tomlplusplus::tomlplusplus Vulkan::Headers $<LINK_ONLY:SDL3::SDL3-static> d3d11 d3d12 dxgi dxguid d3dcompiler ${xaudio2} ole32 windowscodecs dbghelp winmm dwmapi ws2_32 version)
    target_link_libraries(${target} PRIVATE ${GEN}/code.lib delayimp RmlUi::Core freetype)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_DXC_DIR}/dxcompiler.dll ${XBE_DXC_DIR}/dxil.dll
                $<TARGET_FILE_DIR:${target}>)
    if(XBE_VCRUNTIME_DLLS)
        # a target of its own and not a step of the link, so it also runs when only the pinned runtime package changed
        add_custom_target(${target}_vcruntime ALL
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${XBE_VCRUNTIME_DLLS} $<TARGET_FILE_DIR:${target}>
            VERBATIM)
    endif()

    # without a C runtime: the executable passes on what the code calls
    add_library(${target}_code SHARED ${GEN_SOURCES})
    set_target_properties(${target}_code PROPERTIES OUTPUT_NAME ${target} CXX_EXTENSIONS OFF)
    set_source_files_properties(${GEN_SOURCES} PROPERTIES GENERATED TRUE)
    add_dependencies(${target}_code recompile_${target})
    target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target}_code SYSTEM PRIVATE ${XBE_SDK_DIR}/runtime/cpu/freestanding)
    target_compile_definitions(${target}_code PRIVATE X86_GAME_CODE)
    target_link_libraries(${target}_code PRIVATE ${target})
    if(MINGW)
        # as app/game_code.cpp builds it: no entry point, no C runtime, and the two ends of the pseudo relocation list
        # exported for cpu/dispatch.cpp
        set_target_properties(${target}_code PROPERTIES PREFIX "")
        target_compile_options(${target}_code PRIVATE -fms-extensions -O2 -fno-strict-aliasing -nostdinc -nostdinc++ -w)
        target_link_options(${target}_code PRIVATE -fuse-ld=lld -nostdlib -Wl,--entry=
            -Wl,--Xlink=-export:__RUNTIME_PSEUDO_RELOC_LIST__ -Wl,--Xlink=-export:__RUNTIME_PSEUDO_RELOC_LIST_END__
            ${GEN}/exports.def)
    else()
        target_compile_options(${target}_code PRIVATE -fms-compatibility-version=19.40 -O2 -fno-strict-aliasing -nostdinc
            -nostdinc++ -w)
        target_link_options(${target}_code PRIVATE -fuse-ld=lld -Wl,/noentry,/nodefaultlib,/opt:noicf
            -Wl,/def:${GEN}/exports.def)
    endif()
    # a stamp from an earlier build on the executable's first start would outrank this DLL
    add_custom_command(TARGET ${target}_code POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f $<TARGET_FILE_DIR:${target}_code>/${target}_built.txt)
endfunction()
else()
# Off Windows: the same arguments and the same split. The image's code goes to <target>.dylib (macOS) or <target>.so
# beside the executable, which loads it with dlopen: built here from config/<config>, while a release leaves it out and
# the executable builds it from the player's xbe (runtime/app/game_code_sdl.cpp, with the flags written above). The
# executable and the library share no symbol names: cmake/XbeBinding.cmake writes how each reaches the other
# (runtime/cpu/x86_binding.h).
function(add_xbe_image target xbe config partitions game_dir)
    set(GEN ${CMAKE_CURRENT_SOURCE_DIR}/generated/${game_dir})
    set(GEN_SOURCES ${GEN}/x86_func_mapping.cpp)
    math(EXPR last "${partitions} - 1")
    foreach(i RANGE ${last})
        list(APPEND GEN_SOURCES ${GEN}/x86_recomp.${i}.cpp)
    endforeach()
    file(GLOB configs CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/config/*.toml ${XBE_SDK_DIR}/xdk/*/*.toml)
    add_custom_command(
        OUTPUT ${GEN}/codegen.stamp
        BYPRODUCTS ${GEN_SOURCES} ${GEN}/x86_recomp_shared.h ${GEN}/image_symbols.h ${GEN}/hook_exports.h
        COMMAND ${XBE_RECOMP_RUN} config/${config} --xdk ${XBE_SDK_DIR}/xdk
        COMMAND ${CMAKE_COMMAND} -E touch ${GEN}/codegen.stamp
        DEPENDS ${XBE_RECOMP_RUN_DEPENDS} ${configs} ${CMAKE_CURRENT_SOURCE_DIR}/assets/${xbe}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Recompiling ${xbe}"
        VERBATIM)
    add_custom_target(recompile_${target} DEPENDS ${GEN}/codegen.stamp)
    file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/${game_dir}/*.cpp)
    # the xbe's SHA-1: the executable checks the game it finds is the release it was made from
    set(xbe_file ${CMAKE_CURRENT_SOURCE_DIR}/assets/${xbe})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${xbe_file})
    file(SHA1 ${xbe_file} xbe_sha1)
    set(XBE_HASH ${CMAKE_CURRENT_BINARY_DIR}/${target}_xbe.cpp)
    file(CONFIGURE OUTPUT ${XBE_HASH} CONTENT "extern const char kImageSha1[] = \"${xbe_sha1}\";\n")

    # The executable's own sources are compiled as objects first, because the binding is read from them.
    xbe_launcher_files(${target})
    add_library(${target}_host OBJECT ${XBE_RUNTIME_SOURCES} ${XBE_HOST_SOURCES} ${GAME_SOURCES} ${XBE_IMGUI_SOURCES} ${XBE_HASH}
        ${XBE_LAUNCHER_SOURCES} ${${target}_LAUNCHER_FILES})
    add_dependencies(${target}_host recompile_${target})
    target_include_directories(${target}_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target}_host SYSTEM PRIVATE ${imgui_SOURCE_DIR} ${XBE_GLSLANG_INCLUDE}
        ${XBE_LAUNCHER_DOWNLOADS}/stb ${rmlui_SOURCE_DIR}/Backends)
    target_compile_options(${target}_host PRIVATE -fno-strict-aliasing)
    target_compile_definitions(${target}_host PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    # SDL3 plain, not LINK_ONLY: the window, the audio output and the Vulkan surface need its headers too
    target_link_libraries(${target}_host PRIVATE tomlplusplus::tomlplusplus Vulkan::Headers SDL3::SDL3-static RmlUi::Core)
    set(binding ${CMAKE_CURRENT_BINARY_DIR}/${target}_binding.cpp)
    set(host_source ${XBE_COMPILER_DIR}/${target}_host.cpp)
    set(objects ${CMAKE_CURRENT_BINARY_DIR}/${target}_objects.txt)
    file(GENERATE OUTPUT ${objects} CONTENT "$<JOIN:$<TARGET_OBJECTS:${target}_host>,\n>\n")
    # what the library is compiled from besides the generated code: the id of the binding changes with these too
    set(code_inputs ${XBE_COMPILER_HEADERS} ${XBE_SDK_DIR}/runtime/cpu/x86_binding.h ${XBE_FREESTANDING_HEADERS}
        ${XBE_COMPILER_DIR}/clang_compile.txt ${XBE_COMPILER_DIR}/clang_link.txt)
    set(inputs ${CMAKE_CURRENT_BINARY_DIR}/${target}_inputs.txt)
    list(JOIN code_inputs "\n" inputs_text)
    file(CONFIGURE OUTPUT ${inputs} CONTENT "${inputs_text}\n" @ONLY)
    add_custom_command(
        OUTPUT ${binding} ${host_source}
        COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DOBJECTS=${objects} -DINPUTS=${inputs}
                -DSHARED_HEADER=${GEN}/x86_recomp_shared.h -DUNDERSCORE=${APPLE} -DEXE_SOURCE=${binding}
                -DLIBRARY_SOURCE=${host_source} -P ${XBE_SDK_DIR}/cmake/XbeBinding.cmake
        # the list of objects too: without a source the list is shorter, and no file that is left is newer
        DEPENDS $<TARGET_OBJECTS:${target}_host> ${objects} ${inputs} ${code_inputs} ${GEN}/codegen.stamp
                ${XBE_SDK_DIR}/cmake/XbeBinding.cmake
        COMMENT "Binding ${target} to its game code"
        VERBATIM)

    add_executable(${target} $<TARGET_OBJECTS:${target}_host> ${binding})
    add_dependencies(${target} compiler_files)
    target_include_directories(${target} PRIVATE ${XBE_SDK_DIR}/runtime)
    target_link_libraries(${target} PRIVATE SDL3::SDL3-static RmlUi::Core freetype ${XBE_GLSLANG_LIBS} ${XBE_GLSLANG_DEPS}
        ZLIB::ZLIB pthread dl)
    if(APPLE)
        target_link_libraries(${target} PRIVATE "-framework CoreGraphics")
    endif()
    # A release has no local symbols. The overrides are hidden (X86_HOST_EXPORT), so no sub_ name is left in it.
    if(APPLE)
        target_link_options(${target} PRIVATE -g $<$<CONFIG:Release>:-Wl,-x>)
    else()
        target_link_options(${target} PRIVATE -g $<$<CONFIG:Release>:-Wl,--strip-all>)
    endif()

    add_library(${target}_code SHARED ${GEN_SOURCES} ${host_source})
    # relinked after the executable: the executable takes a library without a stamp as current only when it is newer
    set_target_properties(${target}_code PROPERTIES OUTPUT_NAME ${target} PREFIX "" CXX_EXTENSIONS OFF
        LINK_DEPENDS $<TARGET_FILE:${target}>)
    set_source_files_properties(${GEN_SOURCES} PROPERTIES GENERATED TRUE)
    add_dependencies(${target}_code recompile_${target} ${target})
    target_include_directories(${target}_code PRIVATE ${XBE_SDK_DIR}/runtime ${GEN})
    target_include_directories(${target}_code SYSTEM PRIVATE ${XBE_SDK_DIR}/runtime/cpu/freestanding)
    target_compile_definitions(${target}_code PRIVATE X86_GAME_CODE)
    target_compile_options(${target}_code PRIVATE ${XBE_CODE_COMPILE_OPTIONS})
    target_link_options(${target}_code PRIVATE ${XBE_CODE_LINK_OPTIONS})
    # a stamp from an earlier build on the executable's first start would outrank this library
    add_custom_command(TARGET ${target}_code POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f $<TARGET_FILE_DIR:${target}_code>/${target}_built.txt)
endfunction()
endif()
