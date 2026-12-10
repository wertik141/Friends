@echo off
cd /d "%~dp0"
echo ==== Wi-Fy Launcher build ====
if exist WiFyLauncher.exe del /q WiFyLauncher.exe
where g++ >nul 2>nul && goto gcc
where cl >nul 2>nul && goto msvc
echo.
echo No C++ compiler found.
echo Install w64devkit (https://github.com/skeeto/w64devkit/releases), unzip it,
echo run w64devkit.exe and call build.bat from there. Or open "x64 Native Tools Command Prompt for VS".
pause
exit /b 1

:gcc
set RES=
where windres >nul 2>nul && windres app.rc -O coff -o app_res.o && set RES=app_res.o
g++ -std=c++17 -O2 -s -mwindows main.cpp %RES% -o WiFyLauncher.exe -lgdiplus -lwinhttp -lversion -lcrypt32 -lwinmm -lcomdlg32 -lshell32 -lole32 -luser32 -lgdi32 -ladvapi32 -static -static-libgcc -static-libstdc++
goto done

:msvc
rc /nologo app.rc
cl /nologo /std:c++17 /O2 /utf-8 /EHsc main.cpp app.res /Fe:WiFyLauncher.exe /link /SUBSYSTEM:WINDOWS gdiplus.lib winhttp.lib version.lib crypt32.lib winmm.lib comdlg32.lib shell32.lib ole32.lib user32.lib gdi32.lib advapi32.lib
goto done

:done
if exist WiFyLauncher.exe (
  echo.
  echo OK: %~dp0WiFyLauncher.exe
  echo Keep it next to the "assets" and "client-mods" folders.
) else (
  echo BUILD FAILED - copy the error text and send it to Claude.
)
pause
