@echo off
rem Builds parry_trainer.dll (bbhost plugin) with the MSVC in T:\Tools\msvc.
rem Needs MSVC (run from a "x64 Native Tools" prompt, or call vcvars64.bat here) and the Vulkan SDK headers.
if exist "T:\Tools\msvc\setup_x64.bat" call "T:\Tools\msvc\setup_x64.bat"
if not defined VULKAN_SDK set "VULKAN_SDK=T:\Tools\VulkanSDK"
cd /d "%~dp0"
cl /nologo /O2 /MT /LD /EHsc /std:c++20 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /I"%VULKAN_SDK%\Include" parry_trainer.cpp /Fe:parry_trainer.dll /link /DLL
if errorlevel 1 exit /b 1
dumpbin /exports parry_trainer.dll | findstr /i "bb_plugin"
