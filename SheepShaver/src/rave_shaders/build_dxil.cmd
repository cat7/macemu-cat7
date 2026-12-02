@echo off
rem Compile rave.hlsl to DXIL for the SDL3 GPU RAVE back end (Direct3D 12), then run
rem tools/rave/mkshaders.py to embed the result. dxc: Microsoft DirectXShaderCompiler
rem release (v1.9.2609 used), whose dxil.dll signs the output as D3D12 requires.
if "%DXC%"=="" set DXC=dxc
%DXC% -nologo -T vs_6_0 -E rave_vs -Fo rave_vs.dxil rave.hlsl || exit /b 1
%DXC% -nologo -T ps_6_0 -E rave_fs -Fo rave_fs.dxil rave.hlsl || exit /b 1
