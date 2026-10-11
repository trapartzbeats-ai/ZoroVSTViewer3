@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64
cd /d D:\Projects\ZoroVSTViewer3\build
cmake --build . --config Release --target ZoroVSTViewer3
if errorlevel 1 goto :fail
echo BUILD_OK
goto :eof
:fail
echo BUILD_FAILED
exit /b 1
