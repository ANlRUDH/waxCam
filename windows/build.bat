@echo off
setlocal
set "BIN=C:\Users\Attan\devtools\w64devkit\w64devkit\bin"
set "AS=%BIN%\as.exe"
set "WINDRES=%BIN%\windres.exe"
set "GPP=%BIN%\g++.exe"
set "STRIP=%BIN%\strip.exe"

if not exist build mkdir build

echo [1/4] Assembling src\packet_asm.S (x86_64)...
"%AS%" -o build\packet_asm.o src\packet_asm.S
if errorlevel 1 exit /b 1

echo [2/4] Compiling resources (src\app.rc)...
"%WINDRES%" -i src\app.rc -o build\app_res.o -O coff
if errorlevel 1 exit /b 1

echo [3/4] Compiling C++20 Win32 + Winsock2 + GDI+ sources...
"%GPP%" -std=c++20 -O2 -Wall -Wextra -DWAXCAM_USE_X64_ASM -I..\core -municode -mwindows ^
    src\main.cpp ..\core\camera_client.cpp build\packet_asm.o build\app_res.o ^
    -o WaxCam.exe ^
    -static -static-libgcc -static-libstdc++ ^
    -lws2_32 -lgdiplus -lole32 -lshell32 -luuid -ldwmapi
if errorlevel 1 exit /b 1

echo [4/4] Stripping symbols...
"%STRIP%" WaxCam.exe

for %%A in (WaxCam.exe) do echo Built %%A (%%~zA bytes)
