@echo off
REM ===================================================================
REM  keep-vram-alive.cmd - keep your discrete GPU's VRAM resident
REM ===================================================================
REM
REM  Just double-click this. It finds the discrete GPU by itself and
REM  keeps its idle VRAM from being paged out to system RAM.
REM
REM  The integrated GPU is detected (it sits on PCI bus 0) and skipped
REM  automatically - it shares system RAM and has no VRAM to protect.
REM
REM  SELF-CONTAINED: the SYCL runtime DLLs are in this folder, so you do
REM  NOT need Intel oneAPI installed.
REM
REM  OPTIONAL ARGUMENTS (all forwarded to gpu-keepalive.exe):
REM    --list                 show which GPUs were found and which are kept
REM    --name "Pro B70"       keep only the GPU whose name matches
REM    --index 1              keep only device 1 (as numbered by --list)
REM    --watch-process NAME   only work while that process runs
REM    --interval-ms 5000     submit more often
REM
REM    Example: how to only keep VRAM alive while XeStrata runs:
REM      keep-vram-alive.cmd --watch-process xestrata-engine

setlocal
set "HERE=%~dp0"

if not exist "%HERE%gpu-keepalive.exe" (
  echo [keep] gpu-keepalive.exe is missing next to this script.
  exit /b 1
)

REM With no arguments, run with the defaults (auto-detect + 30 s interval).
REM With arguments, pass them through untouched: whatever the user set wins, and
REM a duplicate --interval-ms is avoided by not appending our own.
if "%~1"=="" (
  "%HERE%gpu-keepalive.exe"
) else (
  "%HERE%gpu-keepalive.exe" %*
)

set "RC=%ERRORLEVEL%"
if "%RC%"=="-1073741515" (
  echo.
  echo [keep] gpu-keepalive.exe could not start: a SYCL runtime DLL is missing.
  echo [keep] The required DLLs must sit in this same folder as the exe.
)
endlocal & exit /b %RC%
