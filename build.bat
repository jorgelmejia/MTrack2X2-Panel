@echo off
setlocal

if not exist "build\Release" mkdir "build\Release"

rc /nologo /fo build\Release\mtrack.res src\panel\mtrack.rc
if errorlevel 1 exit /b %errorlevel%

cl /nologo /std:c++20 /EHsc /O2 /W4 /utf-8 /DUNICODE /D_UNICODE src\panel\mtrack_panel.cpp build\Release\mtrack.res /Fe:build\Release\MTrackPanel.exe /Fo:build\Release\mtrack_panel.obj /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib advapi32.lib shell32.lib d2d1.lib dwrite.lib ole32.lib uuid.lib dwmapi.lib
if errorlevel 1 exit /b %errorlevel%

echo Build succeeded: build\Release\MTrackPanel.exe
endlocal
