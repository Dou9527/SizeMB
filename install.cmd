@echo off
setlocal
title SizeMB installer

net session >nul 2>&1
if errorlevel 1 (
    echo.
    echo  [SizeMB] Administrator rights are required.
    echo  Right-click install.cmd and choose "Run as administrator".
    echo.
    if not defined SIZEMB_NOPAUSE pause
    exit /b 1
)

set "DEST=%ProgramFiles%\SizeMB"
set "SRCDLL="
set "TMPDLL=%TEMP%\SizeMB_install_%RANDOM%.dll"
set "CLSID={7C2E5D0A-3B14-4F6E-9A8C-2D6B1F0E4A55}"
set "URL=https://github.com/Dou9527/SizeMB/releases/latest/download/sizemb.dll"

echo  Installing SizeMB...

if exist "%~dp0dist\sizemb.dll" (
    set "SRCDLL=%~dp0dist\sizemb.dll"
) else (
    echo  Downloading sizemb.dll from GitHub Releases...
    powershell -NoProfile -Command "try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12; Invoke-WebRequest -Uri '%URL%' -OutFile '%TMPDLL%' -UseBasicParsing } catch { exit 1 }" >nul 2>&1
    if exist "%TMPDLL%" set "SRCDLL=%TMPDLL%"
)

if not defined SRCDLL (
    echo  [ERROR] Could not obtain sizemb.dll.
    echo  Check your network / proxy, or build it yourself: run build.cmd ^(needs 64-bit MinGW-w64^).
    if not defined SIZEMB_NOPAUSE pause
    exit /b 1
)

echo  Stopping Explorer...
taskkill /f /im explorer.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

if not exist "%DEST%" md "%DEST%"
if exist "%DEST%\sizemb.dll" del /f /q "%DEST%\sizemb.dll" >nul 2>&1
copy /y "%SRCDLL%" "%DEST%\sizemb.dll" >nul
if errorlevel 1 (
    echo  [ERROR] Could not copy sizemb.dll to %DEST%.
    start explorer.exe
    if not defined SIZEMB_NOPAUSE pause
    exit /b 1
)
if exist "%TMPDLL%" del /f /q "%TMPDLL%" >nul 2>&1

reg add "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /ve /d "SizeMB Overlay" /f >nul
reg add "HKLM\SOFTWARE\Classes\CLSID\%CLSID%\InprocServer32" /ve /d "%DEST%\sizemb.dll" /f >nul
reg add "HKLM\SOFTWARE\Classes\CLSID\%CLSID%\InprocServer32" /v ThreadingModel /d "Both" /f >nul
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\ShellIconOverlayIdentifiers\SizeMB" /ve /d "%CLSID%" /f >nul
reg add "HKCU\Software\SizeMB" /v Enabled /t REG_DWORD /d 1 /f >nul
reg add "HKCU\Software\SizeMB" /v Logging /t REG_DWORD /d 0 /f >nul

echo  Starting Explorer...
start explorer.exe

echo.
echo  Done. Open any folder in Details view - the Size column now shows KB / MB / GB.
echo  If a window still shows KB, press F5 once (or wait a second).
echo.
echo  Uninstall later: right-click uninstall.cmd -^> Run as administrator.
echo.
if not defined SIZEMB_NOPAUSE pause
