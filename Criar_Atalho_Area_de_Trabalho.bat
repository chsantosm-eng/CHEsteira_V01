@echo off
chcp 65001 >nul
setlocal
set "APP_DIR=%~dp0"
set "TARGET=%APP_DIR%Iniciar_CHEsteira_App.bat"
set "SHORTCUT=%USERPROFILE%\Desktop\CHEsteira V01.lnk"

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$s=(New-Object -COM WScript.Shell).CreateShortcut('%SHORTCUT%');" ^
  "$s.TargetPath='%TARGET%';" ^
  "$s.WorkingDirectory='%APP_DIR%';" ^
  "$s.Description='CHEsteira V01 - SCADA / IHM Industrial';" ^
  "$s.Save()"

echo.
echo Atalho "CHEsteira V01" criado na Area de Trabalho!
pause
