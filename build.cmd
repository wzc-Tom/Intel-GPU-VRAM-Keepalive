@echo off
REM build.cmd - rebuild gpu-keepalive.exe from keepalive.cpp
REM
REM Needs the Intel oneAPI DPC++/C++ Compiler (icx) with SYCL support.
REM This machine has it at "C:\Program Files (x86)\Intel\oneAPI\compiler\latest".

setlocal
set "HERE=%~dp0"
set "ONEAPI=C:\Program Files (x86)\Intel\oneAPI"

if not exist "%ONEAPI%\setvars.bat" (
  echo [build] Intel oneAPI was not found at "%ONEAPI%".
  echo [build] Install the oneAPI Base Toolkit, or edit ONEAPI in this file.
  exit /b 1
)

call "%ONEAPI%\setvars.bat" intel64 >nul 2>&1
if errorlevel 1 (
  echo [build] setvars.bat failed.
  exit /b 1
)

cd /d "%HERE%"
echo [build] compiling keepalive.cpp ...
icx -fsycl /EHsc -O2 keepalive.cpp -o gpu-keepalive.exe
if errorlevel 1 (
  echo [build] compile failed.
  exit /b 1
)
echo [build] built %HERE%gpu-keepalive.exe

endlocal
