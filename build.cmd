@echo off
REM ---------------------------------------------------------------------------
REM Builds the plugin and its offline tests (x64, MSVC).
REM
REM   build.cmd          build\dps_party_sync.hdll and build\party_sync_tests.exe
REM   build.cmd test     ...then run the tests
REM   build.cmd dist     ...then run the tests and zip the plugin into dist\
REM
REM Nothing here installs into a game. To install, copy the folder from the
REM zip into the game folder (see README.md).
REM ---------------------------------------------------------------------------
setlocal enabledelayedexpansion

if defined VCINSTALLDIR goto :have_env

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"

set "VCVARS="
if exist "%VSWHERE%" (
  for /f "usebackq tokens=*" %%i in (`
    "%VSWHERE%" -latest -prerelease -products * ^
      -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 ^
      -property installationPath 2^>nul
  `) do set "VS=%%i"
  if defined VS if exist "!VS!\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=!VS!\VC\Auxiliary\Build\vcvars64.bat"
  )
)

if not defined VCVARS (
  for %%r in ("%ProgramFiles%" "%ProgramFiles(x86)%") do (
    for %%v in (2026 2022 2019) do (
      for %%e in (Community Professional Enterprise BuildTools Preview) do (
        if not defined VCVARS (
          if exist "%%~r\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=%%~r\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
          )
        )
      )
    )
  )
)

if not defined VCVARS (
  echo ERROR: no MSVC x64 toolset found. Install "Desktop development with C++"
  echo from Visual Studio or the Build Tools for Visual Studio, or run this from
  echo an "x64 Native Tools Command Prompt".
  exit /b 1
)

call "!VCVARS!" >nul
if errorlevel 1 (
  echo ERROR: vcvars64.bat failed.
  exit /b 1
)

:have_env
cd /d "%~dp0"
if not exist build\obj\plugin mkdir build\obj\plugin
if not exist build\obj\tests mkdir build\obj\tests

REM /MT: static CRT, so the plugin needs no VC++ redistributable.
set CFLAGS=/nologo /O2 /MT /W4 /EHsc /std:c++17 /permissive- /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS
set COMMON=src\sync.cpp src\protocol.cpp src\json.cpp src\fsutil.cpp

cl %CFLAGS% /LD /Fo:build\obj\plugin\ /Fe:build\dps_party_sync.hdll ^
   src\plugin.cpp src\steam.cpp %COMMON% /link /NOIMPLIB cabinet.lib
if errorlevel 1 (
  echo BUILD FAILED: plugin
  exit /b 1
)

cl %CFLAGS% /Fo:build\obj\tests\ /Fe:build\party_sync_tests.exe ^
   tests\test_main.cpp %COMMON% /link cabinet.lib
if errorlevel 1 (
  echo BUILD FAILED: tests
  exit /b 1
)

echo built build\dps_party_sync.hdll
if "%~1"=="" goto :eof

build\party_sync_tests.exe
if errorlevel 1 (
  echo TESTS FAILED
  exit /b 1
)
if /i not "%~1"=="dist" goto :eof

for /f "tokens=3 delims= " %%v in ('findstr /c:"PARTY_SYNC_VERSION" src\version.h') do set "VER=%%~v"
set "STAGE=build\stage"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%\hlx\plugins\dps-party-sync"
copy /y build\dps_party_sync.hdll "%STAGE%\hlx\plugins\dps-party-sync\" >nul
copy /y README.md "%STAGE%\hlx\plugins\dps-party-sync\README.md" >nul
if not exist dist mkdir dist
set "ZIP=dist\dps-party-sync-%VER%.zip"
if exist "%ZIP%" del "%ZIP%"
REM Compress-Archive in Windows PowerShell 5.1 writes "\" into entry names,
REM which some unzip tools mishandle; write "/" entries explicitly.
powershell -NoProfile -Command "Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem; $z = [IO.Compression.ZipFile]::Open('%CD%\%ZIP%', 'Create'); foreach ($f in 'dps_party_sync.hdll', 'README.md') { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($z, '%CD%\%STAGE%\hlx\plugins\dps-party-sync\' + $f, 'hlx/plugins/dps-party-sync/' + $f) }; $z.Dispose()"
if errorlevel 1 (
  echo ZIP FAILED
  exit /b 1
)
echo packaged %ZIP%
endlocal
