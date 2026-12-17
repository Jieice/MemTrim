@echo off
setlocal
cd /d "%~dp0"
gcc -O2 -Wall -Wextra -municode -mwindows -finput-charset=UTF-8 ^
  src/main.c src/engine.c src/config.c ^
  -o MemTrim.exe ^
  -lpsapi -lshell32 -ladvapi32 -luser32 -lgdi32 -lkernel32
if errorlevel 1 (
  echo Build FAILED!
  exit /b 1
)
echo Build OK: %~dp0MemTrim.exe
