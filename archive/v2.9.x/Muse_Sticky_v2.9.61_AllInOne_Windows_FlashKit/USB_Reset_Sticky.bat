@echo off
chcp 65001 >nul
setlocal
set "PYTHONUTF8=1"
set "BASE=%~dp0"
set "PY="
where python >nul 2>&1 && set "PY=python"
if "%PY%"=="" where py >nul 2>&1 && set "PY=py -3"
if "%PY%"=="" (
    echo [ERROR] Python 3 not found. Please install Python 3 from https://www.python.org/downloads/
    pause
    exit /b 1
)
%PY% "%BASE%flash_sticky_tui.py" --usb-reset
echo.
pause
