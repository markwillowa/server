@echo off
:: --- CONFIGURATION ---
SET "MSBUILD_PATH=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
SET "SLN_PATH=%~dp0rAthena.sln"

:: Check for Community edition if BuildTools isn't found
if not exist "%MSBUILD_PATH%" (
    SET "MSBUILD_PATH=C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
)

if not exist "%MSBUILD_PATH%" (
    echo Error: MSBuild not found. Please ensure VS 2022 Build Tools are installed.
    pause
    exit
)

:: --- MENU SELECTION ---
:menu
cls
echo ========================================
echo       rAthena Compilation Menu
echo ========================================
echo [1] Build   (Only compiles new/changed files)
echo [2] Rebuild (Cleans and compiles everything)
echo ========================================
echo.
set /p choice="Enter your choice (1 or 2): "

if "%choice%"=="1" (
    SET "TARGET_ACTION=Build"
    goto execute
)
if "%choice%"=="2" (
    SET "TARGET_ACTION=Rebuild"
    goto execute
)

echo.
echo Invalid choice. Please press any key to try again.
pause >nul
goto menu

:: --- EXECUTION ---
:execute
cls
echo ========================================
echo TARGET: %SLN_PATH%
echo STATUS: Starting %TARGET_ACTION%...
echo ========================================

:: /t:%TARGET_ACTION% dynamically passes Build or Rebuild to MSBuild
"%MSBUILD_PATH%" "%SLN_PATH%" /t:%TARGET_ACTION% /p:Configuration=Release /p:Platform=x64 /m

echo.
echo ========================================
echo DONE! You can close this window.
echo ========================================
pause