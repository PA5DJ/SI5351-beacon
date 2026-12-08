@echo off
setlocal EnableExtensions
rem ============================================================================
rem  Build the firmware and flash it to the Arduino Nano with avrdude.
rem
rem    flash_firmware.bat               asks for the COM port
rem    flash_firmware.bat COM5          flashes on COM5
rem    flash_firmware.bat COM5 new      only the new (Optiboot) bootloader, 115200 baud
rem    flash_firmware.bat COM5 old      only the old bootloader, 57600 baud
rem
rem  Without old / new it tries the old bootloader (most Nano clones) first and the
rem  new one when that does not answer. The settings stored in the Nano (EEPROM) stay.
rem  Close SI5351 Beacon first (or press Disconnect): a COM port opens in one program only.
rem ============================================================================

set "PORT=%~1"
set "BOOT=%~2"
set "HEX=%~dp0firmware\hex\SI5351-BEACON.hex"

echo.
echo ============================================================
echo  Step 1 - Build the firmware
echo ============================================================
set "NOPAUSE=1"
call "%~dp0build_firmware.bat"
if errorlevel 1 goto :fail
rem build_firmware.bat runs in its own setlocal: get the toolchain variables again
call "%~dp0firmware\ensure_avr_toolchain.bat" >nul
if errorlevel 1 goto :fail

if not "%PORT%"=="" goto :have_port
echo.
echo ============================================================
echo  Step 2 - Choose the COM port of the Nano
echo ============================================================
powershell -NoProfile -Command "$p = Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '\(COM\d+\)' }; if ($p) { $p | ForEach-Object { '  ' + $_.Name } } else { '  (no COM ports found - is the Nano plugged in?)' }"
echo.
set /p "PORT=COM port of the Nano (e.g. COM5): "
if "%PORT%"=="" goto :no_port

:have_port
echo.
echo ============================================================
echo  Step 3 - Flash on %PORT%
echo ============================================================
rem -D: do not erase the whole chip first - the Arduino bootloader writes page by page,
rem and the EEPROM (the stored settings) is not touched.
if /i "%BOOT%"=="new" goto :try_new
echo  Old bootloader (57600 baud)...
"%AVRDUDE%" -C "%AVRDUDECONF%" -p atmega328p -c arduino -P %PORT% -b 57600 -D -U "flash:w:%HEX%:i"
if not errorlevel 1 goto :done
if /i "%BOOT%"=="old" goto :flash_failed
echo.
echo  The old bootloader did not answer - trying the new one.
:try_new
echo  New bootloader (115200 baud)...
"%AVRDUDE%" -C "%AVRDUDECONF%" -p atmega328p -c arduino -P %PORT% -b 115200 -D -U "flash:w:%HEX%:i"
if errorlevel 1 goto :flash_failed

:done
echo.
echo ============================================================
echo  Done! The firmware is on the Nano (%PORT%).
echo ============================================================
pause
exit /b 0

:no_port
echo.
echo ERROR: no COM port given.
goto :fail

:flash_failed
echo.
echo ERROR: flashing failed. Check the USB cable and the COM port, and close
echo SI5351 Beacon or any serial monitor that has %PORT% open.
:fail
pause
exit /b 1
