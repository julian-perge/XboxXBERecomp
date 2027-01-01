@echo off
setlocal
if "%~3"=="" (
    echo usage: build.bat ^<folder of the game^> ^<program^> ^<title^> 1>&2
    exit /b 2
)
set "SDK=%~dp0"
set "GAME_EXE=%~2"
set "GAME_TITLE=%~3"
set "GAME_XBE=default.xbe"
title %GAME_TITLE% - Build
cd /d "%~1" || exit /b 1
echo.
echo   %GAME_TITLE% - build
echo   ================================================
echo.

set "PF86=%ProgramFiles(x86)%"
set "VSINST=%PF86%\Microsoft Visual Studio\Installer"
set "VSWHERE=%VSINST%\vswhere.exe"
set "OUT=%CD%\out\build\release"

set "SOMEBODY="
if not defined CI "%SystemRoot%\System32\timeout.exe" /t 0 >nul 2>nul && set "SOMEBODY=1"

if not exist assets\%GAME_XBE% goto :nogame

echo [1/3] Toolchain
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo       Visual Studio with the C++ workload was not found.
    echo       Install Visual Studio Community and tick "Desktop development with C++".
    goto :fail
)
call :setuptools
if not defined TOOLS_OK if not defined SOMEBODY goto :byhand
if not defined TOOLS_OK (
    choice /c NY /n /t 600 /d N /m "      Let Visual Studio install the missing components? [Y/N] "
    if not errorlevel 2 goto :byhand
    if errorlevel 3 goto :byhand
    echo       Close Visual Studio if it is open, it will be shut down anyway.
    echo       Installing. Accept the admin prompt, then wait for the installer.
    powershell -NoProfile -Command "Start-Process -Verb RunAs -Wait -FilePath '%VSINST%\setup.exe' -ArgumentList 'modify','--installPath','%VSDIR%','--add','Microsoft.VisualStudio.Component.VC.Llvm.Clang','--add','Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset','--add','Microsoft.VisualStudio.Component.VC.CMake.Project','--passive','--norestart','--force'"
    echo       Press a key once the Visual Studio Installer window has closed.
    pause >nul
    call :setuptools
    if not defined TOOLS_OK goto :byhand
)
echo       clang version %CLANG_VERSION%: %CLANG%
call :read_wanted_clang
if not defined WANTED_CLANG goto :symbols
if not defined CLANG_MAJOR goto :symbols
if %CLANG_MAJOR% lss %WANTED_CLANG% goto :old_clang

:symbols
echo [2/3] XDK symbols
set "BUILT_WITH=out\build\release\built_with.txt"
set "NINJA_LOG=out\build\release\.ninja_log"
set "FRESH="
if not exist out\build\release mkdir out\build\release
call :read_checkout
set "BUILT_COMMIT=%CHECKOUT_COMMIT%"
set "BUILT_CHANGES=%CHECKOUT_CHANGES%"
>"%BUILT_WITH%.new" echo %CLANG%
"%CLANG%" --version >>"%BUILT_WITH%.new" || goto :fail
findstr /v /b /l /c:"built " "%BUILT_WITH%" >"%BUILT_WITH%.last" 2>nul
findstr /v /b /l /c:"built " "%BUILT_WITH%.new" >"%BUILT_WITH%.now" 2>nul
fc /b "%BUILT_WITH%.last" "%BUILT_WITH%.now" >nul 2>nul && goto :configure
if exist "%NINJA_LOG%" echo       the last build had another compiler, or did not name it, so all of it is built again
if exist "%NINJA_LOG%" del "%NINJA_LOG%"
if exist "%NINJA_LOG%" goto :fail
if exist out\build\release\CMakeCache.txt set "FRESH=--fresh"

:configure
cmake --preset release %FRESH% >nul || goto :fail
move /y "%BUILT_WITH%.new" "%BUILT_WITH%" >nul || goto :fail
del "%BUILT_WITH%.last" "%BUILT_WITH%.now"
findstr /b /l /c:"[symbols]" config\game.toml >nul 2>nul && echo       config\game.toml already written && goto :game
cmake --build out\build\release --target xbe_symbols >nul || goto :fail
if not exist config mkdir config
"%OUT%\xbe_symbols.exe" assets\%GAME_XBE% "%SDK%xdk" --library %GAME_EXE%.dll --out config\game.toml || goto :fail

:game
echo [3/3] Game code
echo       first build recompiles %GAME_XBE%, expect 30 to 90 minutes ...
cmake --build out\build\release || goto :fail
call :read_checkout
if not defined BUILT_COMMIT goto :built
if not "%BUILT_COMMIT% %BUILT_CHANGES%"=="%CHECKOUT_COMMIT% %CHECKOUT_CHANGES%" goto :built
call :hash_file EXE_HASH "%GAME_EXE%.exe" || goto :fail
call :hash_file DLL_HASH "%GAME_EXE%.dll" || goto :fail
>>"%BUILT_WITH%" echo built from commit %BUILT_COMMIT%
>>"%BUILT_WITH%" echo built from a checkout %BUILT_CHANGES%
if defined EXE_HASH >>"%BUILT_WITH%" echo built %EXE_HASH% %GAME_EXE%.exe
if defined DLL_HASH >>"%BUILT_WITH%" echo built %DLL_HASH% %GAME_EXE%.dll

:built
echo.
echo   %GAME_TITLE% built.
echo   out\build\release\%GAME_EXE%.exe
echo.
if not defined SOMEBODY exit /b 0
choice /c NY /n /t 600 /d N /m "  Play now? [Y/N] "
if errorlevel 2 if not errorlevel 3 start "" /d "%OUT%" "%OUT%\%GAME_EXE%.exe"
exit /b 0

:hash_file
set "%~1="
if not exist "%OUT%\%~2" exit /b 0
set "FILE_HASH="
for /f "delims=" %%h in ('%SystemRoot%\System32\certutil.exe -hashfile "%OUT%\%~2" SHA256 ^| findstr /r /i /x /c:"[0-9a-f ]*"') do set "FILE_HASH=%%h"
if not defined FILE_HASH (
    echo       certutil gives no SHA-256 of %~2, so the note of this build cannot name it:
    "%SystemRoot%\System32\certutil.exe" -hashfile "%OUT%\%~2" SHA256
    exit /b 1
)
set "%~1=%FILE_HASH: =%"
exit /b 0

:setuptools
set TOOLS_OK=
set MISSING=
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul
set "VSCMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "CLANG="
call :take_clang_for_msvc "%VSDIR%\VC\Tools\Llvm\x64\bin\clang++.exe"
for /f "delims=" %%c in ('where $PATH:clang++.exe 2^>nul') do call :take_clang_for_msvc "%%c"
set "PATH=%VSCMAKE%\CMake\bin;%VSCMAKE%\Ninja;%CLANG_DIR%;%PATH%"
if not defined CLANG set MISSING=%MISSING% clang++
where cmake   >nul 2>nul || set MISSING=%MISSING% cmake
where ninja   >nul 2>nul || set MISSING=%MISSING% ninja
where git     >nul 2>nul || set MISSING=%MISSING% git
if defined MISSING (
    echo       missing:%MISSING%
    exit /b 0
)
set TOOLS_OK=1
exit /b 0

:take_clang_for_msvc
if defined CLANG exit /b 0
if not exist "%~1" exit /b 0
set "CLANG_VERSION="
set "CLANG_MAJOR="
set "CLANG_TARGET="
for /f "tokens=1-3" %%a in ('"%~f1" --version') do (
    if "%%a"=="Target:" set "CLANG_TARGET=%%b"
    if "%%a %%b"=="clang version" for /f "delims=-+abcdefghijklmnopqrstuvwxyz" %%v in ("%%c") do set "CLANG_VERSION=%%v"
)
if not "%CLANG_TARGET%"=="x86_64-pc-windows-msvc" exit /b 0
for /f "delims=." %%m in ("%CLANG_VERSION%") do set "CLANG_MAJOR=%%m"
set "CLANG=%~f1"
set "CLANG_DIR=%~dp1"
set "CLANG_DIR=%CLANG_DIR:~0,-1%"
exit /b 0

:read_checkout
set "CHECKOUT_COMMIT="
set "GAME_COMMIT="
set "SDK_COMMIT="
set "CHECKOUT_CHANGES=without changes"
set "EVERY_CHANGE=--porcelain "--untracked-files=all" "--ignore-submodules=none""
for /f %%c in ('git rev-parse --verify HEAD 2^>nul') do set "GAME_COMMIT=%%c"
for /f %%c in ('git -C "%SDK%." rev-parse --verify HEAD 2^>nul') do set "SDK_COMMIT=%%c"
for /f "delims=" %%c in ('git status %EVERY_CHANGE% 2^>^&1') do set "CHECKOUT_CHANGES=with changes"
for /f "delims=" %%c in ('git -C "%SDK%." status %EVERY_CHANGE% 2^>^&1') do set "CHECKOUT_CHANGES=with changes"
if not defined GAME_COMMIT exit /b 0
if not defined SDK_COMMIT exit /b 0
set "CHECKOUT_COMMIT=%GAME_COMMIT% with sdk %SDK_COMMIT%"
exit /b 0

:read_wanted_clang
set "WANTED_CLANG="
for /f "delims=" %%l in ('findstr /l /c:"expected Clang " "%VCToolsInstallDir%include\yvals_core.h" 2^>nul') do set "WANTED_CLANG=%%l"
if not defined WANTED_CLANG exit /b 0
set "WANTED_CLANG=%WANTED_CLANG:"=%"
set "WANTED_CLANG=%WANTED_CLANG:*expected Clang =%"
for /f "delims=. " %%m in ("%WANTED_CLANG%") do set "WANTED_CLANG=%%m"
for /f "delims=0123456789" %%x in ("%WANTED_CLANG%") do set "WANTED_CLANG="
exit /b 0

:byhand
echo.
echo       Install by hand, then run this again:
echo         clang++ / cmake / ninja  -  Visual Studio Installer, Modify, Individual
echo                                     components: "C++ Clang tools for Windows"
echo                                     and "C++ CMake tools for Windows"
echo         git                      -  https://git-scm.com/download/win
goto :fail

:old_clang
echo       This clang++ is too old: it is version %CLANG_VERSION%, and the C++ library
echo       of Visual Studio wants Clang %WANTED_CLANG% or newer. The library is in
echo         %VCToolsInstallDir%
echo       Update this clang++, or add "C++ Clang tools for Windows" in the Visual
echo       Studio Installer. Then run this again.
goto :fail

:nogame
echo   Put the full game files in the assets folder first:
echo     %CD%\assets
echo   It needs %GAME_XBE% with the game's folders beside it.
goto :fail

:fail
echo.
echo   BUILD FAILED. Read the last message above.
echo.
if defined SOMEBODY "%SystemRoot%\System32\timeout.exe" /t 600
exit /b 1
