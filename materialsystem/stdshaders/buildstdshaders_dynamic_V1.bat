@echo off
rem Builds header (.inc) files only, shaders are compiled at runtime.
rem setlocal: dynamic_shaders never leaks into the calling console, even
rem when the build is interrupted.
setlocal
set dynamic_shaders=1
call buildstdshaders_V1.bat
endlocal
