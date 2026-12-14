@echo off
set "COPIPOP_VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%COPIPOP_VSWHERE%" (
    echo Visual Studio Build Tools with Desktop development with C++ is required.
    exit /b 1
)
for /f "usebackq delims=" %%i in (`"%COPIPOP_VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "COPIPOP_VS=%%i"
if not defined COPIPOP_VS (
    echo Unable to locate the x64 Microsoft C++ compiler.
    exit /b 1
)
call "%COPIPOP_VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
exit /b 0
