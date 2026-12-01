@echo off
REM Build script for S0 — sets up MSVC environment and runs CMake + Ninja

set VCVARSALL="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat"
set CMAKE="X:\_Soft_For_SDF\cmake-4.5.1\cmake-4.5.1-windows-x86_64\bin\cmake.exe"
set NINJA="X:\_Soft_For_SDF\ninja-1.11.1\ninja.exe"

REM Setup MSVC x64 environment
call %VCVARSALL% x64 >nul 2>&1

REM Add Ninja to PATH
set PATH=%PATH%;X:\_Soft_For_SDF\ninja-1.11.1

REM Create build directory
if not exist build mkdir build
cd build

REM Configure with CMake
echo Configuring with CMake...
%CMAKE% .. -G Ninja -DCMAKE_BUILD_TYPE=Debug
if errorlevel 1 (
    echo CMake configuration failed!
    cd ..
    exit /b 1
)

REM Build
echo Building...
ninja
if errorlevel 1 (
    echo Build failed!
    cd ..
    exit /b 1
)

echo.
echo Build successful! Output: build\bin\sdfbench.exe
cd ..
