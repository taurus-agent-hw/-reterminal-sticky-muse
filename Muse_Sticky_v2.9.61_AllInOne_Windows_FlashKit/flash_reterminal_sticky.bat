@echo off
set PORT=%1
if "%PORT%"=="" set /p PORT=Enter COM port (e.g. COM5): 
set BAUD=%2
if "%BAUD%"=="" set BAUD=921600
python -m esptool --chip esp32s3 -p %PORT% -b %BAUD% --before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size keep 0x0 bootloader/bootloader.bin 0x8000 partition_table/partition-table.bin 0x15000 ota_data_initial.bin 0x20000 muse-gadget.bin
pause
