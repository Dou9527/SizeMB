@echo off
setlocal
title SizeMB uninstaller

net session >nul 2>&1
if errorlevel 1 (
    echo.
    echo  [SizeMB] Administrator rights are required.
    echo  Right-click uninstall.cmd and choose "Run as administrator".
    echo.
    if not defined SIZEMB_NOPAUSE pause
    exit /b 1
)

set "CLSID={7C2E5D0A-3B14-4F6E-9A8C-2D6B1F0E4A55}"

echo  Uninstalling SizeMB...
reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\ShellIconOverlayIdentifiers\SizeMB" /f >nul 2>&1
reg delete "HKLM\SOFTWARE\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKCU\Software\SizeMB" /f >nul 2>&1

echo  Stopping Explorer...
taskkill /f /im explorer.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

del /f /q "%ProgramFiles%\SizeMB\sizemb.dll" >nul 2>&1
rd "%ProgramFiles%\SizeMB" >nul 2>&1
del /f /q "%ProgramData%\SizeMB\diag.log" >nul 2>&1
rd "%ProgramData%\SizeMB" >nul 2>&1

echo  Starting Explorer...
start explorer.exe

echo.
echo  Done. Explorer has been restarted; the Size column is back to native KB display.
echo.
if not defined SIZEMB_NOPAUSE pause
