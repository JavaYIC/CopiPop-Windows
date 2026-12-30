@echo off
setlocal
if /i not "%~1"=="--built" (
    call "%~dp0build.cmd" --check
    if errorlevel 1 exit /b 1
)
call "%~dp0toolchain.cmd"
if errorlevel 1 exit /b 1
pushd "%~dp0.."
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /permissive- /utf-8 /W4 /WX /EHsc /O2 /MT /guard:cf /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DMD4C_USE_UTF16 /Fo:build\ /Fe:build\performance.exe tests\performance.cpp build\store.obj build\store_preferences.obj build\store_recovery.obj build\favorites.obj build\note_snapshot.obj build\file_journal.obj build\dialog.obj build\dusk_icons.obj build\clipboard.obj build\thumbnails.obj build\markdown.obj build\md4c.obj build\update_network.obj build\update_install.obj build\app.res /link /LTCG /GUARD:CF /SUBSYSTEM:CONSOLE /MANIFEST:NO user32.lib gdi32.lib gdiplus.lib dwmapi.lib uxtheme.lib comctl32.lib shell32.lib ole32.lib oleacc.lib oleaut32.lib uuid.lib windowscodecs.lib winsqlite3.lib winhttp.lib bcrypt.lib runtimeobject.lib version.lib psapi.lib
if errorlevel 1 goto fail
build\performance.exe 300 128
if errorlevel 1 goto fail
build\performance.exe 1200 16384
if errorlevel 1 goto fail
build\performance.exe 10000 128
if errorlevel 1 goto fail
popd
exit /b 0
:fail
popd
exit /b 1
