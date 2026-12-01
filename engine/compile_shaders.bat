@echo off
setlocal

set DXC=X:\_Soft_For_SDF\dxc-1.9.2609\bin\x64\dxc.exe
set FLAGS=-T cs_6_5 -E main -HV 2021 -Gis -O3 -WX -Zi -Qembed_debug

if not exist build\shaders mkdir build\shaders

echo Compiling brick_clear.hlsl...
%DXC% %FLAGS% -Fo build\shaders\brick_clear.cso shaders\brick_clear.hlsl
if errorlevel 1 goto :error

echo Compiling brick_fill.hlsl...
%DXC% %FLAGS% -Fo build\shaders\brick_fill.cso shaders\brick_fill.hlsl
if errorlevel 1 goto :error

echo Compiling voxelizer.hlsl...
%DXC% %FLAGS% -Fo build\shaders\voxelizer.cso shaders\voxelizer.hlsl
if errorlevel 1 goto :error

echo Compiling raymarcher.hlsl...
%DXC% %FLAGS% -Fo build\shaders\raymarcher.cso shaders\raymarcher.hlsl
if errorlevel 1 goto :error

echo All shaders compiled successfully.
exit /b 0

:error
echo Shader compilation failed!
exit /b 1
