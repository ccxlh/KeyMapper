@echo off
rem ============================================================
rem  KeyMapper v5 (C++/Win32) one-click build script
rem  Env: VS Community 2026 at D:\AI\VisualStudio\VisualStudio
rem       Windows SDK 10.0.26100.0 at D:\Windows Kits\10
rem  Out: KeyMapper_v5.exe / unit_tests.exe / selftest.exe
rem  NOTE: ASCII only (cmd reads bat in ANSI codepage)
rem ============================================================
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "MSVC=D:\AI\VisualStudio\VisualStudio\VC\Tools\MSVC\14.51.36231"
set "SDK=D:\Windows Kits\10"
set "SDKVER=10.0.26100.0"

rem ---- setup toolchain env manually (equivalent to vcvars64.bat) ----
set "PATH=%MSVC%\bin\Hostx64\x64;%SDK%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%MSVC%\include;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\winrt"
set "LIB=%MSVC%\lib\x64;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"

where cl.exe >nul 2>&1
if errorlevel 1 (
    echo [ERROR] cl.exe not found
    exit /b 1
)

echo [1/6] generate key table / icons / rc ...
"C:\Users\caile\.workbuddy\binaries\python\versions\3.13.12\python.exe" gen_key_table.py || exit /b 1
"C:\Users\caile\.workbuddy\binaries\python\versions\3.13.12\python.exe" gen_icon.py || exit /b 1
"C:\Users\caile\.workbuddy\binaries\python\versions\3.13.12\python.exe" gen_rc.py || exit /b 1

echo [2/6] compile resources (app.rc) ...
rc.exe /nologo /fo app.res app.rc || exit /b 1

echo [3/6] compile KeyMapper.exe ...
cl.exe /nologo /O2 /MT /EHsc /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0601 ^
    keymapper.cpp app.res ^
    /Fe:KeyMapper.exe /link /SUBSYSTEM:WINDOWS /MACHINE:X64 /MANIFEST:NO ^
    user32.lib shell32.lib advapi32.lib winmm.lib comctl32.lib gdi32.lib uiautomationcore.lib oleaut32.lib ole32.lib comdlg32.lib || exit /b 1

echo [4/6] compile unit_tests.exe ...
cl.exe /nologo /O2 /MT /EHsc /utf-8 /W3 unit_tests.cpp /Fe:unit_tests.exe /link user32.lib advapi32.lib || exit /b 1

echo [5/6] compile selftest.exe ...
cl.exe /nologo /O2 /MT /EHsc /utf-8 /W3 selftest.cpp /Fe:selftest.exe /link /SUBSYSTEM:CONSOLE /MACHINE:X64 ^
    user32.lib comctl32.lib advapi32.lib || exit /b 1

echo [6/6] run unit tests ...
unit_tests.exe || exit /b 1

for %%f in (KeyMapper.exe unit_tests.exe selftest.exe) do (
    if exist %%f (
        for %%s in (%%f) do echo %%f : %%~zs bytes
    )
)
echo BUILD OK
