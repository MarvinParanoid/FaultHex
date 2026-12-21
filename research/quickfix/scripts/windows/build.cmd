@echo off
rem usage (x64 Native Tools Command Prompt for VS 2022, cmake and ninja on PATH):
rem   scripts\windows\build.cmd <A|B|C> <none|asan>
rem The source tree must be prepared first: bash scripts/prepare_sources.sh <A|B|C>
setlocal
set ROOT=%~dp0..\..
if "%QFP_WORK%"=="" set QFP_WORK=%ROOT%\work
set NAME=%~1-msvc-%~2
where cl.exe >nul 2>&1 || (echo cl.exe not on PATH: open the x64 Native Tools Command Prompt & exit /b 10)
cmake -S "%ROOT%\tests" -B "%QFP_WORK%\build\%NAME%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=cl.exe -DCMAKE_CXX_COMPILER=cl.exe -DQFP_VARIANT=%~1 -DQFP_SANITIZER=%~2 ^
  -DQFP_QUICKFIX_SOURCE_DIR="%QFP_WORK%\src\%~1\quickfix-src" || exit /b 11
cmake --build "%QFP_WORK%\build\%NAME%" || exit /b 12
exit /b 0
