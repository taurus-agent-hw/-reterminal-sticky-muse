@echo off
chcp 65001 >nul
cd /d "%~dp0"
python flash_sticky_tui.py --usb-reset
pause
