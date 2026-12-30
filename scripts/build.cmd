@echo off
setlocal
set "COPIPOP_ROOT=%~dp0.."
call "%~dp0toolchain.cmd"
if errorlevel 1 exit /b 1
set "COPIPOP_OUTPUT=dist\CopiPop.exe"
if /i "%~1"=="--check" set "COPIPOP_OUTPUT=build\CopiPop-check.exe"
pushd "%COPIPOP_ROOT%"
if errorlevel 1 exit /b 1
if not exist build md build
if /i not "%~1"=="--check" if not exist dist md dist
pushd src
rc /nologo /fo ..\build\app.res app.rc
set "COPIPOP_RC_EXIT=%errorlevel%"
popd
if not "%COPIPOP_RC_EXIT%"=="0" (
    popd
    exit /b %COPIPOP_RC_EXIT%
)
cl /nologo /c /utf-8 /W3 /WX /O2 /GL /MT /guard:cf /DMD4C_USE_UTF16 /Fobuild\md4c.obj src\third_party\md4c\md4c.c
if errorlevel 1 (
    popd
    exit /b 1
)
cl /nologo /std:c++17 /permissive- /utf-8 /W4 /WX /EHsc /O2 /MT /guard:cf /Gy /Gw /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DMD4C_USE_UTF16 /GL /Fo:build\ /Fe:%COPIPOP_OUTPUT% src\main.cpp src\dusk_icons.cpp src\dialog.cpp src\markdown.cpp src\clipboard.cpp src\store.cpp src\store_preferences.cpp src\store_recovery.cpp src\favorites.cpp src\note_snapshot.cpp src\file_journal.cpp src\thumbnails.cpp src\update_network.cpp src\update_install.cpp build\md4c.obj build\app.res /link /SUBSYSTEM:WINDOWS /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /LTCG /OPT:REF /OPT:ICF /MANIFEST:NO user32.lib gdi32.lib gdiplus.lib dwmapi.lib uxtheme.lib comctl32.lib shell32.lib ole32.lib oleacc.lib uuid.lib windowscodecs.lib winsqlite3.lib winhttp.lib bcrypt.lib runtimeobject.lib version.lib
set "COPIPOP_BUILD_EXIT=%errorlevel%"
popd
exit /b %COPIPOP_BUILD_EXIT%
