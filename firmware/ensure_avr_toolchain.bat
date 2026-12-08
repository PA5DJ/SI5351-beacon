@echo off
rem ============================================================================
rem  Make sure this machine can build and flash the Nano firmware: the AVR toolchain
rem  (avr-gcc 7.3.0 with avr-libc, the compiler the Arduino IDE uses) and avrdude.
rem
rem  Called by build_firmware.bat and flash_firmware.bat (in the project folder).
rem  Sets AVRBIN (folder of avr-gcc.exe), AVRDUDE and AVRDUDECONF and returns 0;
rem  returns 1 if it could not get there, with a reason on screen.
rem
rem  Deliberately no setlocal: the caller needs those variables afterwards.
rem
rem  When they are missing they are downloaded ONCE from downloads.arduino.cc (the
rem  files the Arduino IDE installs), checked against their SHA-256, and unpacked into
rem  %LOCALAPPDATA%\SI5351Toolkit\avr-toolchain (shared with SI5351 Toolkit: the same
rem  toolchain, fetched once for both) - only the part an ATmega328P needs
rem  (about 90 MB instead of 220). Delete that folder to fetch them again.
rem
rem  NEVER expand these paths inside a parenthesised block: they can hold "(x86)".
rem ============================================================================

rem On the local disk, like the .NET SDK: avr-gcc starts a 13 MB compiler for every source
rem file, and from a network drive that makes a build 7x slower. AVR_TOOLS overrides it.
set "TOOLS=%LOCALAPPDATA%\SI5351Toolkit\avr-toolchain"
if defined AVR_TOOLS set "TOOLS=%AVR_TOOLS%"
for %%i in ("%TOOLS%") do set "TOOLS=%%~fi"

set "GCCVER=7.3.0-atmel3.6.1-arduino7"
set "GCCURL=https://downloads.arduino.cc/tools/avr-gcc-7.3.0-atmel3.6.1-arduino7-i686-w64-mingw32.zip"
set "GCCSHA=a54f64755fff4cb792a1495e5defdd789902a2a3503982e81b898299cf39800e"
set "GCCDIR=%TOOLS%\avr-gcc"

set "DUDEVER=8.0.0-arduino1"
set "DUDEURL=https://downloads.arduino.cc/tools/avrdude_8.0-arduino.1_Windows_32bit.tar.gz"
set "DUDESHA=833aa1a66a8e70cd597fcfdbd7e559a91a00eca1d7aa3be2ce9bcadf7ccb987c"
set "DUDEDIR=%TOOLS%\avrdude"

set "TAR=%SystemRoot%\System32\tar.exe"
set "WORK=%TEMP%\si5351-avr-toolchain"

set "AVRBIN=%GCCDIR%\bin"
set "AVRDUDE=%DUDEDIR%\bin\avrdude.exe"
set "AVRDUDECONF=%DUDEDIR%\etc\avrdude.conf"

call :check_gcc
if errorlevel 1 call :install_gcc
if errorlevel 1 exit /b 1

call :check_dude
if errorlevel 1 call :install_dude
if errorlevel 1 exit /b 1

echo  avr-gcc : %GCCVER%  (%GCCDIR%)
echo  avrdude : %DUDEVER%  (%DUDEDIR%)
exit /b 0

rem ---- avr-gcc --------------------------------------------------------------

:check_gcc
if not exist "%AVRBIN%\avr-gcc.exe" exit /b 1
if not exist "%GCCDIR%\VERSION.txt" exit /b 1
findstr /x /c:"%GCCVER%" "%GCCDIR%\VERSION.txt" >nul
exit /b %ERRORLEVEL%

:install_gcc
echo.
echo ============================================================
echo  AVR compiler not found - fetching avr-gcc %GCCVER% (52 MB, once)
echo ============================================================
if not exist "%TAR%" goto :no_tar
set "ARCHIVE=%TEMP%\avr-gcc-%GCCVER%.zip"
call :download "%GCCURL%" "%ARCHIVE%" "%GCCSHA%"
if errorlevel 1 exit /b 1

echo  Unpacking...
if exist "%WORK%" rd /s /q "%WORK%"
mkdir "%WORK%"
"%TAR%" -xf "%ARCHIVE%" -C "%WORK%"
if errorlevel 1 goto :unpack_failed
if not exist "%WORK%\avr\bin\avr-gcc.exe" goto :unpack_failed

echo  Keeping what the ATmega328P (avr5) needs...
rem The other AVR families' libraries, GCC plugin headers and the build-tool leftovers go.
if exist "%GCCDIR%" rd /s /q "%GCCDIR%"
robocopy "%WORK%\avr" "%GCCDIR%" /E /NFL /NDL /NJH /NJS /NP /XD avr25 avr3 avr31 avr35 avr4 avr51 avr6 avrtiny avrxmega2 avrxmega3 avrxmega4 avrxmega5 avrxmega6 avrxmega7 tiny-stack plugin libiberty install-tools /XF libiberty.a avr-gdb*.exe >nul
if errorlevel 8 goto :copy_failed
rem register headers: io.h picks iom328p.h for the ATmega328P, the other 300 are not used
for %%f in ("%GCCDIR%\avr\include\avr\io*.h") do if /i not "%%~nxf"=="io.h" if /i not "%%~nxf"=="iom328p.h" del /q "%%f"
> "%GCCDIR%\VERSION.txt" echo %GCCVER%
rd /s /q "%WORK%"
del /q "%ARCHIVE%" >nul 2>&1
call :check_gcc
if errorlevel 1 goto :copy_failed
echo  avr-gcc installed.
exit /b 0

rem ---- avrdude --------------------------------------------------------------

:check_dude
if not exist "%AVRDUDE%" exit /b 1
if not exist "%AVRDUDECONF%" exit /b 1
if not exist "%DUDEDIR%\VERSION.txt" exit /b 1
findstr /x /c:"%DUDEVER%" "%DUDEDIR%\VERSION.txt" >nul
exit /b %ERRORLEVEL%

:install_dude
echo.
echo ============================================================
echo  avrdude not found - fetching avrdude %DUDEVER% (2 MB, once)
echo ============================================================
if not exist "%TAR%" goto :no_tar
set "ARCHIVE=%TEMP%\avrdude-%DUDEVER%.tar.gz"
call :download "%DUDEURL%" "%ARCHIVE%" "%DUDESHA%"
if errorlevel 1 exit /b 1
if exist "%WORK%" rd /s /q "%WORK%"
mkdir "%WORK%"
"%TAR%" -xzf "%ARCHIVE%" -C "%WORK%"
if errorlevel 1 goto :unpack_failed
if not exist "%WORK%\avrdude_Windows_32bit\bin\avrdude.exe" goto :unpack_failed
if exist "%DUDEDIR%" rd /s /q "%DUDEDIR%"
robocopy "%WORK%\avrdude_Windows_32bit" "%DUDEDIR%" /E /NFL /NDL /NJH /NJS /NP >nul
if errorlevel 8 goto :copy_failed
> "%DUDEDIR%\VERSION.txt" echo %DUDEVER%
rd /s /q "%WORK%"
del /q "%ARCHIVE%" >nul 2>&1
call :check_dude
if errorlevel 1 goto :copy_failed
echo  avrdude installed.
exit /b 0

rem ---- helpers --------------------------------------------------------------

rem :download url file sha256 - keeps a file already there when its hash is right
:download
set "DL_URL=%~1"
set "DL_FILE=%~2"
set "DL_SHA=%~3"
if exist "%DL_FILE%" call :verify && exit /b 0
echo  From : %DL_URL%
echo  To   : %DL_FILE%
where curl >nul 2>&1
if errorlevel 1 goto :dl_ps
curl -L --fail --progress-bar -o "%DL_FILE%" "%DL_URL%"
if errorlevel 1 goto :download_failed
goto :dl_check
:dl_ps
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ProgressPreference='SilentlyContinue'; try { Invoke-WebRequest -Uri $env:DL_URL -OutFile $env:DL_FILE -UseBasicParsing } catch { exit 1 }"
if errorlevel 1 goto :download_failed
:dl_check
call :verify
if errorlevel 1 goto :hash_failed
exit /b 0

:verify
powershell -NoProfile -ExecutionPolicy Bypass -Command "if ((Get-FileHash -Algorithm SHA256 -LiteralPath $env:DL_FILE).Hash -ieq $env:DL_SHA) { exit 0 } else { exit 1 }"
exit /b %ERRORLEVEL%

rem ---- outcomes -------------------------------------------------------------

:no_tar
echo.
echo  ERROR: %SystemRoot%\System32\tar.exe is missing (it comes with Windows 10 1803 and later).
exit /b 1

:download_failed
echo.
echo  ERROR: the download failed. Check the internet connection and run this again.
exit /b 1

:hash_failed
echo.
echo  ERROR: the downloaded file does not have the expected SHA-256 - not used.
del /q "%DL_FILE%" >nul 2>&1
exit /b 1

:unpack_failed
echo.
echo  ERROR: unpacking the download failed.
exit /b 1

:copy_failed
echo.
echo  ERROR: copying the toolchain to %TOOLS% failed.
exit /b 1
