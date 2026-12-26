@echo off
setlocal
cd /d "%~dp0"

if defined MINGW_HOME set "PATH=%MINGW_HOME%\bin;%PATH%"
where g++ >nul 2>&1
if errorlevel 1 (
    echo  [ERROR] g++ not found.
    echo  Install a 64-bit MinGW-w64 toolchain (x86_64, UCRT or MSVCRT), add its bin folder to PATH
    echo  or set MINGW_HOME, then run this script again.
    exit /b 1
)

if not exist dist mkdir dist

g++ -O2 -shared -static -DUNICODE -D_UNICODE -o dist\sizemb.dll src\sizemb.cpp -lole32 -lshlwapi -lpsapi -ladvapi32 -luser32 -luuid
if errorlevel 1 (
    echo  [ERROR] Build failed.
    exit /b 1
)

echo  Built dist\sizemb.dll
echo  Run install.cmd as administrator to install the freshly built DLL.
