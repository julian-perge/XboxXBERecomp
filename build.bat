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

if not exist assets\%GAME_XBE% goto :nogame

echo [1/3] Toolchain
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo       Visual Studio with the C++ workload was not found.
    echo       Install Visual Studio Community and tick "Desktop development with C++".
    goto :fail
)
set "LLVM=%VSDIR%\VC\Tools\Llvm\x64\bin"
call :setuptools
if not defined TOOLS_OK if defined CI goto :byhand
if not defined TOOLS_OK (
    choice /c YN /n /m "      Let Visual Studio install the missing components? [Y/N] "
    if errorlevel 2 goto :byhand
    echo       Close Visual Studio if it is open, it will be shut down anyway.
    echo       Installing. Accept the admin prompt, then wait for the installer.
    powershell -NoProfile -Command "Start-Process -Verb RunAs -Wait -FilePath '%VSINST%\setup.exe' -ArgumentList 'modify','--installPath','%VSDIR%','--add','Microsoft.VisualStudio.Component.VC.Llvm.Clang','--add','Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset','--add','Microsoft.VisualStudio.Component.VC.CMake.Project','--passive','--norestart','--force'"
    echo       Press a key once the Visual Studio Installer window has closed.
    pause >nul
    call :setuptools
    if not defined TOOLS_OK goto :byhand
)
for /f "tokens=*" %%v in ('clang++ --version ^| findstr /i version') do echo       %%v
set "CLANG_DIR="
set "CLANG_TARGET="
for /f "tokens=1*" %%a in ('clang++ --version') do (
    if "%%a"=="InstalledDir:" set "CLANG_DIR=%%b"
    if "%%a"=="Target:" set "CLANG_TARGET=%%b"
)
if /i not "%CLANG_DIR%"=="%LLVM%" goto :not_of_visual_studio
if not "%CLANG_TARGET%"=="x86_64-pc-windows-msvc" goto :not_of_visual_studio

echo [2/3] XDK symbols
set "FRESH_AFTER_ANOTHER_COMPILER="
for /d %%d in (out\build\release\CMakeFiles\*) do if exist "%%d\CMakeCXXCompiler.cmake" (
    findstr /i /l /c:"%LLVM:\=/%/clang++.exe" "%%d\CMakeCXXCompiler.cmake" >nul || set "FRESH_AFTER_ANOTHER_COMPILER=--fresh"
)
if defined FRESH_AFTER_ANOTHER_COMPILER echo       the last build had another compiler, so all of it is built again
cmake --preset release %FRESH_AFTER_ANOTHER_COMPILER% >nul || goto :fail
findstr /b /l /c:"[symbols]" config\game.toml >nul 2>nul && echo       config\game.toml already written && goto :game
cmake --build out\build\release --target xbe_symbols >nul || goto :fail
if not exist config mkdir config
"%OUT%\xbe_symbols.exe" assets\%GAME_XBE% "%SDK%xdk" --library %GAME_EXE%.dll --out config\game.toml || goto :fail

:game
echo [3/3] Game code
echo       first build recompiles %GAME_XBE%, expect 30 to 90 minutes ...
cmake --build out\build\release || goto :fail

echo.
echo   %GAME_TITLE% built.
echo   out\build\release\%GAME_EXE%.exe
echo.
if defined CI exit /b 0
choice /c YN /n /m "  Play now? [Y/N] "
if not errorlevel 2 (start "" /d "%OUT%" "%OUT%\%GAME_EXE%.exe") else (pause)
exit /b 0

:setuptools
set TOOLS_OK=
set MISSING=
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul
set "VSCMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%LLVM%;%VSCMAKE%\CMake\bin;%VSCMAKE%\Ninja;%PATH%"
if not exist "%LLVM%\clang++.exe" set MISSING=%MISSING% clang++
where cmake   >nul 2>nul || set MISSING=%MISSING% cmake
where ninja   >nul 2>nul || set MISSING=%MISSING% ninja
where git     >nul 2>nul || set MISSING=%MISSING% git
if defined MISSING (
    echo       missing:%MISSING%
    exit /b 0
)
set TOOLS_OK=1
exit /b 0

:byhand
echo.
echo       Install by hand, then run this again:
echo         clang++ / cmake / ninja  -  Visual Studio Installer, Modify, Individual
echo                                     components: "C++ Clang tools for Windows"
echo                                     and "C++ CMake tools for Windows"
echo         git                      -  https://git-scm.com/download/win
goto :fail

:not_of_visual_studio
echo       This clang++ is not the one of Visual Studio:
echo         folder "%CLANG_DIR%", target "%CLANG_TARGET%"
echo       Visual Studio has its own in
echo         "%LLVM%"
echo       Repair "C++ Clang tools for Windows" in the Visual Studio Installer, then run this again.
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
if not defined CI pause
exit /b 1
