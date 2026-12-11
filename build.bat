@echo off
rem Builds wrapper\build\port\Release\dinput.dll and the language launcher ForceCommander.exe (32-bit). Needs Visual Studio 2022 with the C++ desktop tools.
setlocal
set "CMAKE=%ProgramFiles%\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" set CMAKE=cmake
cd /d "%~dp0"
if not exist wrapper\build\CMakeCache.txt (
    "%CMAKE%" -S wrapper -B wrapper\build -A Win32 || exit /b 1
)
"%CMAKE%" --build wrapper\build --config Release -- /m /v:minimal || exit /b 1
if exist game\Resource copy /y wrapper\build\port\Release\dinput.dll game\Resource\ >nul
if exist game\Resource copy /y wrapper\build\launcher\Release\ForceCommander.exe game\ >nul
echo wrapper\build\port\Release\dinput.dll
