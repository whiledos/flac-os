@echo off
rem Starts FlacOS in QEMU.
rem   run.bat            build if needed, then start
rem   run.bat rebuild    always rebuild first
rem   run.bat serial     also attach the serial console (COM1) to this window
rem   run.bat install    start the live system with a blank second disk (build\target.img) to install onto
rem   run.bat installed  start the installed system (build\target.img) on its own
rem   run.bat setup      boot the FlacOS Setup disk (build\setup.img) like a PC with a blank disk: install, restart, and the new system starts
setlocal
set "ROOT=%~dp0"
set "SCOOP_DIR=%SCOOP%"
if "%SCOOP_DIR%"=="" set "SCOOP_DIR=%USERPROFILE%\scoop"

rem ---- QEMU is the default; set FLAC_VM=vmware to run in VMware Workstation/Player instead ----
if /i not "%FLAC_VM%"=="vmware" goto :qemu
if /i "%~1"=="rebuild" python "%ROOT%build.py" clean
python "%ROOT%build.py" vmware
set "RC=%errorlevel%"
if "%RC%"=="0" exit /b 0
if not "%RC%"=="3" exit /b %RC%
echo VMware was not found - falling back to QEMU.
:qemu

rem ---- locate QEMU ----
set "QEMU="
if exist "%SCOOP_DIR%\apps\qemu\current\qemu-system-x86_64.exe" set "QEMU=%SCOOP_DIR%\apps\qemu\current\qemu-system-x86_64.exe"
if "%QEMU%"=="" if exist "%ProgramFiles%\qemu\qemu-system-x86_64.exe" set "QEMU=%ProgramFiles%\qemu\qemu-system-x86_64.exe"
if "%QEMU%"=="" for /f "delims=" %%I in ('where qemu-system-x86_64.exe 2^>nul') do if "%QEMU%"=="" set "QEMU=%%I"
if "%QEMU%"=="" (
    echo QEMU not found. Install it with:  scoop install qemu
    exit /b 1
)
for %%I in ("%QEMU%") do set "QEMU_DIR=%%~dpI"
if not exist "%QEMU_DIR%share\edk2-x86_64-code.fd" (
    echo UEFI firmware not found in "%QEMU_DIR%share".
    exit /b 1
)

rem ---- build ----
rem always run the (incremental) build so a stale image from an older version is never started
if /i "%~1"=="rebuild" python "%ROOT%build.py" clean
echo Building...
if /i "%~1"=="setup" ( python "%ROOT%build.py" setup ) else ( python "%ROOT%build.py" )
if errorlevel 1 ( echo Build failed. & exit /b 1 )

rem ---- firmware (UEFI) ----
set "CODE=%QEMU_DIR%share\edk2-x86_64-code.fd"
set "VARS_SRC=%QEMU_DIR%share\edk2-i386-vars.fd"
set "VARS=%ROOT%build\ovmf_vars.fd"
if not exist "%VARS%" copy /y "%VARS_SRC%" "%VARS%" >nul

set "SERIAL="
if /i "%~1"=="serial" set "SERIAL=-serial stdio"
set "DISK0=%ROOT%build\static.img"
set "DISK1="
set "EXTRA="
if /i "%~1"=="setup" (
    if exist "%ROOT%build\target.img" del /q "%ROOT%build\target.img"
    python "%ROOT%build.py" mktarget
    set "DISK0=%ROOT%build\setup.img"
    set "DISK1=-drive file=%ROOT%build\target.img,format=raw,if=ide,index=1"
    set "EXTRA=-no-reboot"
)
if /i "%~1"=="install" python "%ROOT%build.py" mktarget
if /i "%~1"=="install" set "DISK1=-drive file=%ROOT%build\target.img,format=raw,if=ide,index=1"
if /i "%~1"=="installed" set "DISK0=%ROOT%build\target.img"
if /i "%~1"=="installed" if not exist "%DISK0%" (
    echo There is no installed system yet: run "run.bat install" and use Applications ^> Install FlacOS first.
    exit /b 1
)

rem Hardware acceleration (Windows Hypervisor Platform) is ~5x faster than pure emulation.
rem Needs the "Windows Hypervisor Platform" feature; falls back to software emulation if unavailable.
call :run "whpx,kernel-irqchip=off"
if errorlevel 1 (
    echo.
    echo WHPX is not available - falling back to software emulation ^(slower^).
    echo Enable "Windows Hypervisor Platform" in "Turn Windows features on or off" for a smooth desktop.
    call :run tcg
)
rem ---- Setup restarts the machine when it is done: QEMU exits, and the new system starts from the new disk ----
if /i not "%~1"=="setup" goto :end
python "%ROOT%build.py" isinstalled
if errorlevel 1 (
    echo Setup did not finish; nothing was installed.
    goto :end
)
echo.
echo Setup finished. Restarting from the new disk...
set "DISK0=%ROOT%build\target.img"
set "DISK1="
set "EXTRA="
call :run "whpx,kernel-irqchip=off"
if errorlevel 1 call :run tcg
:end
endlocal
exit /b 0

:run
"%QEMU%" -accel %~1 -name "FlacOS" -machine pc -m 256M -cpu qemu64,-svm ^
  -drive if=pflash,format=raw,readonly=on,file="%CODE%" ^
  -drive if=pflash,format=raw,file="%VARS%" ^
  -drive file="%DISK0%",format=raw,if=ide,index=0 %DISK1% ^
  -netdev user,id=net0 -device e1000,netdev=net0 ^
  -vga none -device virtio-vga,xres=1280,yres=800 -audiodev dsound,id=snd0 -device AC97,audiodev=snd0 -display gtk,grab-on-hover=on,zoom-to-fit=off,show-menubar=off %SERIAL% %EXTRA%
exit /b %errorlevel%
