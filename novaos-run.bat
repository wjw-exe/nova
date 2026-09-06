@echo off
rem ============================================================
rem  NovaOS launcher
rem
rem  Finds qemu-system-i386.exe, then finds the BIOS firmware
rem  that must sit next to it, then boots novaos.img.
rem
rem  QEMU cannot find its own firmware when it is launched from
rem  a directory other than the one it was installed into, which
rem  is why "could not load PC BIOS 'bios-256k.bin'" appears.
rem  Passing -L explicitly fixes it.
rem
rem  Output is deliberately ASCII only: a GBK console mangles
rem  UTF-8 and turns diagnostics into unreadable boxes.
rem ============================================================
setlocal enabledelayedexpansion

cd /d "%~dp0"
set "IMG=%~dp0novaos.img"

if not exist "%IMG%" (
    echo ERROR: novaos.img not found next to this script.
    echo        Looked for: %IMG%
    echo.
    pause
    exit /b 1
)

rem ---- locate qemu-system-i386.exe --------------------------------
set "QEXE="
set "QDIR="

for %%P in (
    "d:\Program Files\qemu\qemu-system-i386.exe"
    "%~dp0mingw64\bin\qemu-system-i386.exe"
    "C:\Program Files\qemu\qemu-system-i386.exe"
    "d:\ai\qemu\qemu-system-i386.exe"
) do (
    if not defined QEXE (
        if exist %%~P (
            set "QEXE=%%~P"
            set "QDIR=%%~dpP"
        )
    )
)

rem fall back to whatever is on PATH
if not defined QEXE (
    for /f "delims=" %%F in ('where qemu-system-i386.exe 2^>nul') do (
        if not defined QEXE (
            set "QEXE=%%~F"
            set "QDIR=%%~dpF"
        )
    )
)

if not defined QEXE (
    echo ERROR: qemu-system-i386.exe not found.
    echo.
    echo Searched:
    echo   d:\Program Files\qemu\
    echo   %~dp0mingw64\bin\
    echo   C:\Program Files\qemu\
    echo   d:\ai\qemu\
    echo   PATH
    echo.
    echo Install QEMU, or edit the list at the top of this script.
    echo.
    pause
    exit /b 1
)

echo QEMU    : %QEXE%

rem ---- locate the firmware directory -------------------------------
rem QEMU needs the directory that *contains* bios-256k.bin.
rem MSYS2 puts it in share\qemu\, the standard installer in share\.
set "LDIR="

if exist "%QDIR%share\qemu\bios-256k.bin" set "LDIR=%QDIR%share\qemu"
if not defined LDIR if exist "%QDIR%share\bios-256k.bin"  set "LDIR=%QDIR%share"
if not defined LDIR if exist "%QDIR%pc-bios\bios-256k.bin" set "LDIR=%QDIR%pc-bios"
if not defined LDIR if exist "%QDIR%bios-256k.bin"        set "LDIR=%QDIR%"

if not defined LDIR (
    echo.
    echo ERROR: bios-256k.bin not found under:
    echo   %QDIR%
    echo.
    echo This QEMU install is incomplete - it has the executable but
    echo no firmware. Reinstall it, or run:
    echo   pacman -S mingw-w64-x86_64-qemu
    echo.
    pause
    exit /b 1
)

echo FIRMWARE: %LDIR%
echo IMAGE   : %IMG%
echo.
echo Starting NovaOS... close the window or press Ctrl+Alt+G to release
echo the mouse and keyboard.
echo.

"%QEXE%" -L "%LDIR%" ^
    -drive file="%IMG%",format=raw,if=ide ^
    -m 256 ^
    -rtc base=localtime ^
    -nic user,model=rtl8139

if errorlevel 1 (
    echo.
    echo QEMU exited with an error.
    pause
)

endlocal
