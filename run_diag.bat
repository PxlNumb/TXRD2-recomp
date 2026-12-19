@echo off
rem Diagnostic run: collects everything in ONE go and zips it.
rem Usage:  run_diag.bat "C:\path\SLUS_213.94" "C:\path\GameFolder"
if "%~2"=="" (
  echo Usage: run_diag.bat "C:\path\SLUS_213.94" "C:\path\GameFolder"
  exit /b 1
)
set EE_STATS=1
set EE_TRACE_RPC=1
set EE_TRACE_CD=1
set EE_WATCH=
set EE_WATCHW=3f3c50-3f3c90
set EE_DUMP=600
set EE_DUMP_ALL=

set EE_EXIT=900
if exist diag rmdir /s /q diag
mkdir diag
dir /s /b "%~2" > diag\arquivos.txt 2>&1
build\Release\txrd2.exe "%~1" --disc "%~2" > diag\saida.txt 2>&1
move /y calls.txt diag\ >nul 2>&1
move /y mem_dump_*.bin diag\ >nul 2>&1
tar -a -c -f diag.zip diag
echo.
echo Pronto. Envie o arquivo diag.zip (nesta pasta).
