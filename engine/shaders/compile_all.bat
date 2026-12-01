@echo off
set DXC=X:\_Soft_For_SDF\dxc-1.9.2609\bin\x64\dxc.exe

%DXC% -T cs_6_0 -E CSMain brick_clear.hlsl -Fo brick_clear.cso
%DXC% -T cs_6_0 -E CSMain brick_fill.hlsl -Fo brick_fill.cso
%DXC% -T cs_6_0 -E CSMain voxelizer.hlsl -Fo voxelizer.cso
%DXC% -T cs_6_0 -E CSMain raymarcher.hlsl -Fo raymarcher.cso

echo Done.
