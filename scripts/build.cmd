@echo off
setlocal
set "COPIPOP_ROOT=%~dp0.."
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
pushd "%COPIPOP_ROOT%"
if errorlevel 1 exit /b 1
if not exist build md build
if not exist dist md dist
pushd src
rc /nologo /fo ..\build\app.res app.rc
set "COPIPOP_RC_EXIT=%errorlevel%"
popd
if not "%COPIPOP_RC_EXIT%"=="0" (
    popd
    exit /b %COPIPOP_RC_EXIT%
)
cl /nologo /std:c++17 /permissive- /utf-8 /W4 /EHsc /O2 /GL /MT /Gy /Gw /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /Fo:build\ /Fe:dist\CopiPop.exe src\main.cpp src\dialog.cpp src\clipboard.cpp src\store.cpp src\update_network.cpp src\update_install.cpp build\app.res /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /MANIFEST:NO user32.lib gdi32.lib comctl32.lib shell32.lib ole32.lib uuid.lib windowscodecs.lib winsqlite3.lib winhttp.lib bcrypt.lib runtimeobject.lib version.lib
set "COPIPOP_BUILD_EXIT=%errorlevel%"
popd
exit /b %COPIPOP_BUILD_EXIT%
