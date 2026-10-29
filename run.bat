@echo off
rem Starts Vivid OS in QEMU.
rem   run.bat            build if needed, then start
rem   run.bat rebuild    always rebuild first
rem   run.bat serial     also attach the serial console (COM1) to this window
rem   run.bat install    start the live system with a blank second disk (build\target.img) to install onto
rem   run.bat installed  start the installed system (build\target.img) on its own
setlocal
set "ROOT=%~dp0"
set "SCOOP_DIR=%SCOOP%"
if "%SCOOP_DIR%"=="" set "SCOOP_DIR=%USERPROFILE%\scoop"

rem ---- QEMU is the default; set VIVID_VM=vmware to run in VMware Workstation/Player instead ----
if /i not "%VIVID_VM%"=="vmware" goto :qemu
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
python "%ROOT%build.py" || ( echo Build failed. & exit /b 1 )

rem ---- firmware (UEFI) ----
set "CODE=%QEMU_DIR%share\edk2-x86_64-code.fd"
set "VARS_SRC=%QEMU_DIR%share\edk2-i386-vars.fd"
set "VARS=%ROOT%build\ovmf_vars.fd"
if not exist "%VARS%" copy /y "%VARS_SRC%" "%VARS%" >nul

set "SERIAL="
if /i "%~1"=="serial" set "SERIAL=-serial stdio"
set "DISK0=%ROOT%build\static.img"
set "DISK1="
if /i "%~1"=="install" python "%ROOT%build.py" mktarget
if /i "%~1"=="install" set "DISK1=-drive file=%ROOT%build\target.img,format=raw,if=ide,index=1"
if /i "%~1"=="installed" set "DISK0=%ROOT%build\target.img"
if /i "%~1"=="installed" if not exist "%DISK0%" (
    echo There is no installed system yet: run "run.bat install" and use Applications ^> Install Vivid first.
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
endlocal
exit /b 0

:run
"%QEMU%" -accel %~1 -name "Vivid OS" -machine pc -m 256M -cpu qemu64,-svm ^
  -drive if=pflash,format=raw,readonly=on,file="%CODE%" ^
  -drive if=pflash,format=raw,file="%VARS%" ^
  -drive file="%DISK0%",format=raw,if=ide,index=0 %DISK1% ^
  -netdev user,id=net0 -device e1000,netdev=net0 ^
  -vga none -device virtio-vga,xres=1280,yres=800 -audiodev dsound,id=snd0 -device AC97,audiodev=snd0 -display gtk,grab-on-hover=on,zoom-to-fit=off,show-menubar=off %SERIAL%
exit /b %errorlevel%
