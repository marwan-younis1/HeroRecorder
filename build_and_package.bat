@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"

echo ===================================================
echo   HeroRecorder v3.0.0 - Build, Test and Package
echo ===================================================

echo [1/5] Setting up MSVC C++20 Build Environment...
if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
    call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
) else (
    echo [WARN] vcvars64.bat not found at default paths; assuming environment is already configured.
)

echo [2/5] Running CMake Release Build...
cmake -S . -B build_v3 -G Ninja -DCMAKE_BUILD_TYPE=Release
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CMake configure failed!
    exit /b %ERRORLEVEL%
)
cmake --build build_v3 --target HeroRecorder HeroRecorderTest
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Build failed!
    exit /b %ERRORLEVEL%
)

echo [3/5] Running Test Suite (HeroRecorderTest.exe)...
if exist "rnnoise_stereo.dll" (
    copy /Y "rnnoise_stereo.dll" "build_v3\rnnoise_stereo.dll" >nul
)
"build_v3\HeroRecorderTest.exe"
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Tests failed! Aborting packaging.
    exit /b %ERRORLEVEL%
)

if not exist "dist" mkdir "dist"

echo [4/5] Building Installer with Inno Setup (if available)...
set "ISCC_PATH="
if exist "%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe" set "ISCC_PATH=%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe"
if not defined ISCC_PATH if exist "%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe" set "ISCC_PATH=%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
if not defined ISCC_PATH if exist "%ProgramFiles%\Inno Setup 6\ISCC.exe" set "ISCC_PATH=%ProgramFiles%\Inno Setup 6\ISCC.exe"
if not defined ISCC_PATH (
    where iscc.exe >nul 2>nul
    if %ERRORLEVEL% EQU 0 set "ISCC_PATH=iscc.exe"
)

if defined ISCC_PATH (
    echo Found ISCC: "!ISCC_PATH!"
    "!ISCC_PATH!" installer.iss
    if !ERRORLEVEL! NEQ 0 (
        echo [ERROR] Inno Setup compilation failed!
        exit /b !ERRORLEVEL!
    )
) else (
    echo [INFO] ISCC.exe not found; skipping installer build and continuing with portable package.
)

echo [5/5] Creating Portable ZIP and SHA256SUMS.txt...
set "PORTABLE_ZIP=dist\HeroRecorder_Portable_v3.0.0.zip"
if exist "%PORTABLE_ZIP%" del /F /Q "%PORTABLE_ZIP%"
powershell -NoProfile -Command "Compress-Archive -Path 'build_v3\HeroRecorder.exe','rnnoise_stereo.dll','LICENSE','THIRD_PARTY_NOTICES.txt','README.md','TESTERS_README.txt' -DestinationPath '%PORTABLE_ZIP%' -Force"
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to create portable ZIP!
    exit /b %ERRORLEVEL%
)

powershell -NoProfile -Command "$lines = @(); if (Test-Path 'dist\HeroRecorder_Setup_v3.0.0.exe') { $h = (Get-FileHash 'dist\HeroRecorder_Setup_v3.0.0.exe' -Algorithm SHA256).Hash.ToLower(); $lines += \"$h  HeroRecorder_Setup_v3.0.0.exe\" }; if (Test-Path '%PORTABLE_ZIP%') { $h = (Get-FileHash '%PORTABLE_ZIP%' -Algorithm SHA256).Hash.ToLower(); $lines += \"$h  HeroRecorder_Portable_v3.0.0.zip\" }; Set-Content -Path 'dist\SHA256SUMS.txt' -Value $lines -Encoding ASCII"
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to write dist\SHA256SUMS.txt!
    exit /b %ERRORLEVEL%
)

echo ===================================================
echo   PACKAGING COMPLETE!
echo ===================================================
exit /b 0
