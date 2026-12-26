@echo off
chcp 65001 >nul
setlocal
set "APP_DIR=%~dp0"
set "APP_URL=file:///%APP_DIR:\=/%index.html"

echo Iniciando CHEsteira V01 — SCADA / IHM Desktop...

:: Tenta Microsoft Edge em modo App (janela dedicada sem abas)
where msedge >nul 2>&1
if %errorlevel%==0 (
    start "" msedge --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

if exist "%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe" (
    start "" "%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe" --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

if exist "%ProgramFiles%\Microsoft\Edge\Application\msedge.exe" (
    start "" "%ProgramFiles%\Microsoft\Edge\Application\msedge.exe" --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

:: Tenta Google Chrome em modo App
where chrome >nul 2>&1
if %errorlevel%==0 (
    start "" chrome --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

if exist "%ProgramFiles%\Google\Chrome\Application\chrome.exe" (
    start "" "%ProgramFiles%\Google\Chrome\Application\chrome.exe" --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

if exist "%ProgramFiles(x86)%\Google\Chrome\Application\chrome.exe" (
    start "" "%ProgramFiles(x86)%\Google\Chrome\Application\chrome.exe" --app="%APP_URL%" --window-size=1280,820
    exit /b 0
)

:: Fallback: abre no navegador padrão
start "" "%APP_DIR%index.html"
exit /b 0
