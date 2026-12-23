@echo off
setlocal
rem Use the local script in this PowerShell process only. Never change the machine policy.
powershell.exe -NoLogo -NoProfile -ExecutionPolicy RemoteSigned -File "%~dp0run.ps1" %*
exit /b %ERRORLEVEL%
