@echo off
setlocal

rem This script builds all the shaders... like you're a real game or something.

set BUILD_SHADER=call buildshaders_V2.bat

set SOURCE_DIR="..\..\"
set GAME_DIR="..\..\..\game\hl2"

%BUILD_SHADER% stdshader_dx9_20b       -game %GAME_DIR% -source %SOURCE_DIR%
%BUILD_SHADER% stdshader_dx9_20b_new   -game %GAME_DIR% -source %SOURCE_DIR%
%BUILD_SHADER% stdshader_dx9_30        -game %GAME_DIR% -source %SOURCE_DIR% -force30
%BUILD_SHADER% stdshader_dx11          -game %GAME_DIR% -source %SOURCE_DIR% -force50

rem RaphaelIT7: Copy shaders over into override folders so that engine loads our shaders instead of Valve's.
if "%dynamic_shaders%" == "1" goto :eof
xcopy shaders\fxc "..\..\_game_files\shaders\fxc" /i /y /q
xcopy shaders\fxc "..\..\..\game\extra_files\shaders\fxc" /i /y /q