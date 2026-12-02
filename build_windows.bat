@echo off
rem Build txrd2 on Windows.  Usage:  build_windows.bat "C:\path\to\SLUS_213.94"
rem Needs: Python 3, CMake, Visual Studio with "Desktop development with C++".
rem Run it from a "x64 Native Tools Command Prompt for VS" (or Developer Command Prompt).
if "%~1"=="" (
  echo Usage: build_windows.bat "C:\path\to\SLUS_213.94"
  exit /b 1
)
python tools\recomp.py "%~1" || exit /b 1
cmake -S . -B build -A x64 || exit /b 1
cmake --build build --config Release || exit /b 1
echo.
echo Done. Run:  build\Release\txrd2.exe "%~1"
