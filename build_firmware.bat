@echo off
setlocal EnableExtensions
rem ============================================================================
rem  Build the SI5351 Beacon firmware for the Nano with avr-gcc - no Arduino IDE, PlatformIO or Python.
rem
rem  Sources (all in the project):
rem    firmware\src\            the firmware (main.cpp)
rem    firmware\arduino\        Arduino AVR core 1.8.6 (Nano variant, Wire, EEPROM)
rem  The compiler (avr-gcc) comes from firmware\ensure_avr_toolchain.bat, which
rem  downloads it once when it is not there.
rem
rem  Result: firmware\hex\SI5351-BEACON.hex (one file for the old and the new bootloader).
rem  Same flags as the Arduino IDE for "Arduino Nano".
rem
rem  Set NOPAUSE=1 to run without the pause at the end (used by the other scripts).
rem ============================================================================

set "FW=%~dp0firmware"
rem object files on the local disk: much faster than on a network drive
set "OUT=%TEMP%\si5351-beacon-firmware-build"
set "HEXDIR=%FW%\hex"
set "HEX=%HEXDIR%\SI5351-BEACON.hex"
set "MCU=atmega328p"
set "FLASHMAX=30720"
set "RAMMAX=2048"

set "CORE=%FW%\arduino\cores\arduino"
set "VARIANT=%FW%\arduino\variants\eightanaloginputs"
set "WIRE=%FW%\arduino\libraries\Wire\src"
set "EEPROMLIB=%FW%\arduino\libraries\EEPROM\src"

echo.
echo ============================================================
echo  Step 1 - Check the AVR toolchain
echo ============================================================
call "%FW%\ensure_avr_toolchain.bat"
if errorlevel 1 goto :fail

set "CC=%AVRBIN%\avr-gcc.exe"
set "CXX=%AVRBIN%\avr-g++.exe"
set "AR=%AVRBIN%\avr-gcc-ar.exe"
set "OBJCOPY=%AVRBIN%\avr-objcopy.exe"
set "SIZE=%AVRBIN%\avr-size.exe"

set "DEFS=-mmcu=%MCU% -DF_CPU=16000000L -DARDUINO=10819 -DARDUINO_AVR_NANO -DARDUINO_ARCH_AVR -DBUFFER_LENGTH=10 -DTWI_BUFFER_LENGTH=10 -DSERIAL_TX_BUFFER_SIZE=16"
set "INCS=-I"%CORE%" -I"%VARIANT%" -I"%WIRE%" -I"%WIRE%\utility" -I"%EEPROMLIB%""
set "CFLAGS=-c -g -Os -w -std=gnu11 -ffunction-sections -fdata-sections -flto -fno-fat-lto-objects %DEFS% %INCS%"
set "CXXFLAGS=-c -g -Os -w -std=gnu++11 -fpermissive -fno-exceptions -ffunction-sections -fdata-sections -fno-threadsafe-statics -Wno-error=narrowing -flto %DEFS% %INCS%"
set "SFLAGS=-c -g -x assembler-with-cpp -flto %DEFS% %INCS%"
set "LDFLAGS=-w -Os -g -flto -fuse-linker-plugin -Wl,--gc-sections -mmcu=%MCU%"

echo.
echo ============================================================
echo  Step 2 - Compile
echo ============================================================
if exist "%OUT%" rd /s /q "%OUT%"
mkdir "%OUT%\core" "%OUT%\lib" "%OUT%\src"
set "FAILED="

echo  Arduino core...
for %%f in ("%CORE%\*.c" "%CORE%\*.cpp" "%CORE%\*.S") do call :compile "%%~ff" "%OUT%\core"
echo  Libraries...
call :compile "%WIRE%\Wire.cpp" "%OUT%\lib"
call :compile "%WIRE%\utility\twi.c" "%OUT%\lib"
echo  Firmware...
for %%f in ("%FW%\src\*.cpp" "%FW%\src\*.c") do call :compile "%%~ff" "%OUT%\src"
if defined FAILED goto :build_failed

echo.
echo ============================================================
echo  Step 3 - Link
echo ============================================================
rem The object lists go in response files (@file): gcc does not expand wildcards itself.
rem gcc reads "\" in them as an escape, so the paths are written with "/".
for %%f in ("%OUT%\core\*.o") do call :addobj "%%~ff" "%OUT%\core.rsp"
for %%f in ("%OUT%\src\*.o" "%OUT%\lib\*.o") do call :addobj "%%~ff" "%OUT%\link.rsp"
call :addobj "%OUT%\core.a" "%OUT%\link.rsp"
"%AR%" rcs "%OUT%\core.a" "@%OUT%\core.rsp"
if errorlevel 1 goto :build_failed
"%CC%" %LDFLAGS% -o "%OUT%\firmware.elf" "@%OUT%\link.rsp" -lm
if errorlevel 1 goto :build_failed
"%OBJCOPY%" -O ihex -R .eeprom "%OUT%\firmware.elf" "%OUT%\firmware.hex"
if errorlevel 1 goto :build_failed

echo.
echo ============================================================
echo  Step 4 - Size
echo ============================================================
rem flash = .text + .data, RAM = .data + .bss
set "TEXT=0" & set "DATA=0" & set "BSS=0"
rem "call" keeps cmd from stripping the quotes of the two paths
for /f "tokens=1,2" %%a in ('call "%SIZE%" -A "%OUT%\firmware.elf"') do call :section %%a %%b
set /a FLASH=TEXT+DATA, RAM=DATA+BSS
if %FLASH%==0 goto :build_failed
set /a FLASHPCT=FLASH*100/FLASHMAX, RAMPCT=RAM*100/RAMMAX
echo  Flash: %FLASH% of %FLASHMAX% bytes (%FLASHPCT% %%)
echo  RAM  : %RAM% of %RAMMAX% bytes (%RAMPCT% %%)
if %FLASH% GTR %FLASHMAX% goto :too_big

if not exist "%HEXDIR%" mkdir "%HEXDIR%"
copy /y "%OUT%\firmware.hex" "%HEX%" >nul

echo.
echo ============================================================
echo  Done!  %HEX%
echo  Flash it with flash_firmware.bat
echo ============================================================
if not defined NOPAUSE pause
exit /b 0

rem ---- helpers ----------------------------------------------------------------

rem :compile source outdir - by extension; a failure sets FAILED and goes on (all errors shown)
:compile
set "SRCF=%~1"
set "OBJF=%~2\%~n1%~x1.o"
if /i "%~x1"==".c"   "%CC%"  %CFLAGS%   "%SRCF%" -o "%OBJF%"
if /i "%~x1"==".cpp" "%CXX%" %CXXFLAGS% "%SRCF%" -o "%OBJF%"
if /i "%~x1"==".S"   "%CC%"  %SFLAGS%   "%SRCF%" -o "%OBJF%"
if errorlevel 1 (
    echo  FAILED: %~nx1
    set "FAILED=1"
)
exit /b 0

:addobj
set "OBJP=%~1"
set "OBJP=%OBJP:\=/%"
>> "%~2" echo "%OBJP%"
exit /b 0

:section
if "%1"==".text" set "TEXT=%2"
if "%1"==".data" set "DATA=%2"
if "%1"==".bss"  set "BSS=%2"
exit /b 0

:build_failed
echo.
echo ERROR: the firmware build failed - see the messages above.
goto :fail

:too_big
echo.
echo ERROR: the firmware does not fit in the Nano's flash.
goto :fail

:fail
if not defined NOPAUSE pause
exit /b 1
