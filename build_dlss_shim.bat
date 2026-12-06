@echo off
rem Builds dlss_shim.dll (DLSS through NVIDIA NGX) with MSVC; the game itself is built by build.bat (llvm-mingw).
rem Needs Visual Studio 2022 or its Build Tools. Output: third_party\dlss\lib\dlss_shim.dll (shipped prebuilt).
setlocal
set VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
if not exist build-shim mkdir build-shim
cl /nologo /O2 /MT /EHsc /LD /std:c++17 /Ithird_party\vulkan\include /Ithird_party\dlss\include src\dlss_shim\dlss_shim.cpp ^
   /Fobuild-shim\ /Fdbuild-shim\ /Fethird_party\dlss\lib\dlss_shim.dll /link third_party\dlss\lib\nvsdk_ngx_s.lib advapi32.lib user32.lib /IMPLIB:build-shim\dlss_shim.lib || exit /b 1
echo Compilado: third_party\dlss\lib\dlss_shim.dll
