@echo off
setlocal
call "%~dp0build.cmd" --check
if errorlevel 1 exit /b 1
call "%~dp0toolchain.cmd"
if errorlevel 1 exit /b 1
pushd "%~dp0.."
if errorlevel 1 exit /b 1
set "FLAGS=/nologo /std:c++17 /permissive- /utf-8 /W4 /WX /EHsc /O2 /MT /guard:cf /Gy /Gw /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DMD4C_USE_UTF16 /Fo:build\"
set "LIBS=user32.lib gdi32.lib comctl32.lib shell32.lib ole32.lib oleacc.lib oleaut32.lib uuid.lib windowscodecs.lib winsqlite3.lib winhttp.lib bcrypt.lib runtimeobject.lib version.lib"
cl %FLAGS% /Fe:build\sync-tests.exe tests\favorites_sync.cpp build\store.obj build\store_preferences.obj build\store_recovery.obj build\favorites.obj build\note_snapshot.obj build\file_journal.obj build\clipboard.obj /link /LTCG /GUARD:CF %LIBS%
if errorlevel 1 goto failed
build\sync-tests.exe
if errorlevel 1 goto failed
cl %FLAGS% /Fe:build\crash-tests.exe tests\crash_recovery.cpp build\store.obj build\store_preferences.obj build\store_recovery.obj build\favorites.obj build\note_snapshot.obj build\file_journal.obj build\clipboard.obj /link /LTCG /GUARD:CF %LIBS%
if errorlevel 1 goto failed
build\crash-tests.exe
if errorlevel 1 goto failed
cl %FLAGS% /Fe:build\sea-rows.exe tests\sea_rows.cpp /link /GUARD:CF user32.lib
if errorlevel 1 goto failed
build\sea-rows.exe
if errorlevel 1 goto failed
cl %FLAGS% /Fe:build\shortcut-labels.exe tests\shortcut_labels.cpp /link /GUARD:CF
if errorlevel 1 goto failed
build\shortcut-labels.exe
if errorlevel 1 goto failed
cl %FLAGS% /Fe:build\native-clipboard.exe tests\native_clipboard.cpp build\clipboard.obj /link /LTCG /GUARD:CF %LIBS%
if errorlevel 1 goto failed
cl %FLAGS% /c tests\installer_fixture.cpp
if errorlevel 1 goto failed
for %%n in (1 2) do (
    rc /nologo /d TEST_BUILD=%%n /fo build\fixture-%%n.res tests\installer_fixture.rc
    if errorlevel 1 goto failed
    link /nologo /LTCG /GUARD:CF /SUBSYSTEM:WINDOWS /OUT:build\fixture-%%n.exe build\installer_fixture.obj build\fixture-%%n.res build\update_network.obj %LIBS%
    if errorlevel 1 goto failed
)
cl %FLAGS% /MP /Fe:build\quality-tests.exe tests\runner.cpp tests\storage_checks.cpp tests\clipboard_checks.cpp tests\update_checks.cpp tests\ui_checks.cpp build\store.obj build\store_preferences.obj build\store_recovery.obj build\favorites.obj build\note_snapshot.obj build\file_journal.obj build\dialog.obj build\dusk_icons.obj build\thumbnails.obj build\markdown.obj build\md4c.obj build\update_install.obj build\app.res /link gdiplus.lib dwmapi.lib uxtheme.lib /LTCG /GUARD:CF /SUBSYSTEM:CONSOLE /MANIFEST:NO %LIBS%
if errorlevel 1 goto failed
build\quality-tests.exe %*
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
