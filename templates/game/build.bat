@echo off
setlocal
set "ERRORLEVEL="
set "GAME_EXE=Game"
set "GAME_TITLE=Game Title"

for %%s in ("%~dp0sdk" "%~dp0..\.." "%~dp0..\XboxXBERecomp" "%~dp0..\XboxXBE-Recomp") do if exist "%%~s\cmake\XbeRecomp.cmake" (
    call "%%~s\build.bat" "%~dp0." "%GAME_EXE%" "%GAME_TITLE%"
    goto :done
)
echo   The SDK is not in %~dp0sdk. Run: git submodule update --init
if not defined CI pause
exit /b 1
:done
exit /b %errorlevel%
