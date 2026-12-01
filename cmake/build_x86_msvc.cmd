@echo off
setlocal
set "VCVARS=%~1"
set "RSP=%~2"
call "%VCVARS%" >NUL
if errorlevel 1 exit /b %errorlevel%
cl.exe /nologo "@%RSP%"
exit /b %errorlevel%
