@echo off
setlocal

set PROJ=%~dp0..\src\SI5351Beacon\SI5351Beacon.csproj
set PUBLISHDIR=%~dp0build
set ISS=%~dp0si5351beacon.iss
set FWDIR=%~dp0..\firmware
rem ISCC comes from ensure_inno_setup.bat (step 1), which also fetches Inno Setup when it is missing.
rem Its path can hold "(x86)": NEVER expand it inside a parenthesised block.

echo.
echo ============================================================
echo  Step 1 - Check the build tools
echo ============================================================
call "%~dp0ensure_dotnet_sdk.bat"
if errorlevel 1 (
    pause
    exit /b 1
)

call "%~dp0ensure_inno_setup.bat"
if errorlevel 1 goto :no_inno
goto :tools_ok

:no_inno
pause
exit /b 1

:tools_ok

echo.
echo ============================================================
echo  Step 2 - Clear old setup EXEs and the old build
echo ============================================================
if exist "%~dp0SI5351BeaconSetup_*.exe" del /q "%~dp0SI5351BeaconSetup_*.exe"
if exist "%~dp0SI5351BeaconSetup_*.zip" del /q "%~dp0SI5351BeaconSetup_*.zip"
if exist "%~dp0SI5351BeaconSetup_*.sha256.txt" del /q "%~dp0SI5351BeaconSetup_*.sha256.txt"
if exist "%PUBLISHDIR%" rd /s /q "%PUBLISHDIR%"

echo.
echo ============================================================
echo  Step 3 - dotnet publish (framework-dependent, Release)
echo ============================================================
"%DOTNET%" publish "%PROJ%" -c Release -r win-x64 --self-contained false -o "%PUBLISHDIR%"
if errorlevel 1 (
    echo.
    echo ERROR: dotnet publish failed.
    pause
    exit /b 1
)

echo.
echo ============================================================
echo  Step 4 - Firmware for the Nano (avr-gcc, fetched once when missing)
echo ============================================================
rem build_firmware.bat in the project folder; its .hex goes into the setup ({app}\Firmware).
mkdir "%PUBLISHDIR%\Firmware" >nul 2>&1
set "NOPAUSE=1"
call "%~dp0..\build_firmware.bat"
if errorlevel 1 goto :fw_failed
copy /y "%FWDIR%\hex\SI5351-BEACON.hex" "%PUBLISHDIR%\Firmware\SI5351-BEACON.hex" >nul
copy /y "%FWDIR%\PROTOCOL.md" "%PUBLISHDIR%\Firmware\PROTOCOL.md" >nul
echo Firmware added to the setup.
goto :fw_done

:fw_failed
echo.
echo ERROR: the firmware build failed.
pause
exit /b 1

:fw_done

echo.
echo ============================================================
echo  Step 5 - Inno Setup compile SI5351 Beacon
echo ============================================================
"%ISCC%" "%ISS%"
if errorlevel 1 (
    echo.
    echo ERROR: SI5351 Beacon Inno Setup compile failed.
    pause
    exit /b 1
)

echo.
echo ============================================================
echo  Step 6 - Pack the setup EXE and the release notes into a ZIP of the same name
echo ============================================================
set "SETUPEXE="
for %%F in ("%~dp0SI5351BeaconSetup_*.exe") do set "SETUPEXE=%%~nxF"
if not defined SETUPEXE goto :no_setup
rem the release notes go along: what is new and fixed, for the user (RELEASE_NOTES.txt in the repository root)
if not exist "%~dp0..\RELEASE_NOTES.txt" goto :no_notes
"%SystemRoot%\System32\tar.exe" -a -c -f "%~dp0%SETUPEXE:.exe=.zip%" --options zip:compression=store -C "%~dp0." "%SETUPEXE%" -C "%~dp0.." RELEASE_NOTES.txt
if errorlevel 1 goto :zip_failed
echo Packed: "%~dp0%SETUPEXE:.exe=.zip%"

echo.
echo ============================================================
echo  Step 7 - SHA-256 of the setup and the ZIP
echo ============================================================
set "B_DIR=%~dp0"
set "B_EXE=%SETUPEXE%"
set "B_ZIP=%SETUPEXE:.exe=.zip%"
set "B_SHA=%SETUPEXE:.exe=.sha256.txt%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; $l = foreach ($n in $env:B_EXE, $env:B_ZIP) { (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $env:B_DIR $n)).Hash.ToLower() + '  ' + $n }; Set-Content -LiteralPath (Join-Path $env:B_DIR $env:B_SHA) -Value $l -Encoding ascii; $l"
if errorlevel 1 echo WARNING: the SHA-256 could not be worked out. The setup and the ZIP are fine.

echo.
echo ============================================================
echo  Done!
echo  Setup EXE  : %~dp0%SETUPEXE%
echo  Setup ZIP  : same folder, same name, .zip
echo  Build files: %PUBLISHDIR%\
echo ============================================================
pause
exit /b 0

:no_setup
echo.
echo ERROR: no SI5351BeaconSetup_*.exe found to pack.
pause
exit /b 1

:no_notes
echo.
echo ERROR: RELEASE_NOTES.txt is missing in the repository root.
pause
exit /b 1

:zip_failed
echo.
echo ERROR: packing the setup into a ZIP failed.
pause
exit /b 1
