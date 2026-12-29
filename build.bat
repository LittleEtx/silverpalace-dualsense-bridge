@echo off
setlocal
cd /d "%~dp0"

where cl.exe >nul 2>nul
if errorlevel 1 (
  echo Please run this from an "x64 Native Tools Command Prompt for VS".
  exit /b 1
)

if not exist dist mkdir dist

pushd dist

echo [1/2] Building dist\dsound.dll
cl /nologo /std:c++17 /O2 /MT /EHsc /LD ..\src\dsound_proxy.cpp ^
  /Fo:dsound_proxy.obj /Fe:dsound.dll /link /MACHINE:X64 /OUT:dsound.dll /IMPLIB:dsound_proxy.lib setupapi.lib hid.lib user32.lib
if errorlevel 1 (popd & exit /b 1)

echo [2/2] Building dist\test_xinput.exe
cl /nologo /O2 /MT /EHsc ..\tools\test_xinput.cpp ^
  /Fe:test_xinput.exe /Fo:test_xinput.obj /link xinput.lib
if errorlevel 1 (popd & exit /b 1)

popd

echo Built dist\dsound.dll and dist\test_xinput.exe
endlocal
